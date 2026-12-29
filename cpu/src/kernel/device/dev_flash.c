/*----------------------------------------------------------------------

                     This file is part of Freetribe

                https://github.com/bangcorrupt/freetribe

                                License

                   GNU AFFERO GENERAL PUBLIC LICENSE
                      Version 3, 19 November 2007

                           AGPL-3.0-or-later

 Freetribe is free software: you can redistribute it and/or modify it
under the terms of the GNU Affero General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
                  (at your option) any later version.

     Freetribe is distributed in the hope that it will be useful,
      but WITHOUT ANY WARRANTY; without even the implied warranty
        of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
          See the GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
 along with this program. If not, see <https://www.gnu.org/licenses/>.

                       Copyright bangcorrupt 2023

----------------------------------------------------------------------*/

/**
 *  @file   dev_flash.c
 *
 *  @brief  Flash memory device driver.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "ft_error.h"

#include "per_spi.h"

#include "dev_dsp.h"
#include "dev_flash.h"

/// TODO: Use device layer delay, or SPI peripheral timing.
#include "svc_delay.h"

/*----- Macros -------------------------------------------------------*/

// Flash shares SPI1 with the DSP, each has its own chip select and format.
#define FLASH_SPI SPI_1
#define FLASH_SPI_CHIP_SELECT 1
#define FLASH_SPI_DATA_FORMAT 3
#define FLASH_SPI_CHAR_LENGTH 8

// FLASH_READ has no dummy byte, which limits its clock.
#define FLASH_SPI_FREQ SPI_FREQ_30_MHZ

/// TODO: typedef enum {} t_flash_command;
#define WRITE_IN_PROGRESS 0x01
#define WRITE_ENABLE_LATCH 0x02
#define PROGRAM_FAIL 0x20
#define ERASE_FAIL 0x40

#define FLASH_PAGE_PROGRAM 0x02
#define FLASH_READ 0x03
#define FLASH_WRITE_ENABLE 0x06
#define FLASH_SECTOR_ERASE 0x20

#define FLASH_READ_STATUS 0x05
#define FLASH_READ_SECURITY 0x2b
#define FLASH_READ_ID 0x9f
#define FLASH_GANG_BLOCK_UNLOCK 0x98

#define PAGE_LENGTH 0x100
#define SECTOR_LENGTH 0x1000

#define SECTOR_OFFSET_MASK (SECTOR_LENGTH - 1)

// Reads are divided so the DSP does not wait long for the bus.
#define READ_LENGTH 0x100

// Erasing a sector is the slowest of the operations used here.
#define FLASH_TIMEOUT_US 1000000

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

static uint8_t g_sector_buffer[SECTOR_LENGTH];

/*----- Static function prototypes -----------------------------------*/

static void _flash_transfer(const uint8_t *p_command, uint32_t command_length,
                            const uint8_t *p_tx, uint8_t *p_rx, uint32_t len);
static void _flash_command(uint8_t command);
static void _flash_command_address(uint8_t command, uint32_t address,
                                   const uint8_t *p_tx, uint8_t *p_rx,
                                   uint32_t len);

static uint8_t _read_register(uint8_t command);
static t_status _flash_wait(void);
static t_status _write_enable(void);
static t_status _sector_erase(uint32_t address);
static t_status _sector_program(uint32_t address, const uint8_t *p_src);
static t_status _sector_modify(uint32_t address, uint32_t offset,
                               const uint8_t *p_src, uint32_t len);

/*----- Extern variable definitions ----------------------------------*/

/*----- Extern function implementations ------------------------------*/

t_status dev_flash_init(void) {

    t_spi_format format = {
        .instance = FLASH_SPI,
        .index = FLASH_SPI_DATA_FORMAT,
        .freq = FLASH_SPI_FREQ,
        .char_length = FLASH_SPI_CHAR_LENGTH,
    };

    // Sets up the bus, if the DSP did not do it before.
    dev_dsp_spi_acquire();

    per_spi_set_data_format(&format);

    dev_dsp_spi_release();

    return SUCCESS;
}

/// JEDEC manufacturer, memory type and density. 0 or 0xffffff if no answer.
uint32_t flash_id(void) {

    uint8_t command = FLASH_READ_ID;
    uint8_t id[3];

    _flash_transfer(&command, 1, NULL, id, sizeof(id));

    return ((uint32_t)id[0] << 16) | ((uint32_t)id[1] << 8) | id[2];
}

t_status flash_read(uint32_t src, uint8_t *p_dest, uint32_t len) {

    // Wait for any write operations to complete.
    t_status result = _flash_wait();

    while (result == SUCCESS && len) {

        uint32_t length = len < READ_LENGTH ? len : READ_LENGTH;

        _flash_command_address(FLASH_READ, src, NULL, p_dest, length);

        src += length;
        p_dest += length;
        len -= length;
    }

    return result;
}

/**
 * @brief   Write to flash, keeping the rest of the sectors involved.
 *
 * Contents of a whole sector are lost if power fails during the operation.
 */
t_status flash_write(uint32_t dest, const uint8_t *p_src, uint32_t len) {

    t_status result = SUCCESS;

    while (result == SUCCESS && len) {

        uint32_t offset = dest & SECTOR_OFFSET_MASK;
        uint32_t length = SECTOR_LENGTH - offset;

        if (length > len) {
            length = len;
        }

        if (length == SECTOR_LENGTH) {

            result = _sector_erase(dest);

            if (result == SUCCESS) {
                result = _sector_program(dest, p_src);
            }

        } else {
            result = _sector_modify(dest - offset, offset, p_src, length);
        }

        p_src += length;
        dest += length;
        len -= length;
    }

    return result;
}

bool flash_verify(uint32_t flash_addr, const uint8_t *p_ram_data,
                  uint32_t len) {

    uint8_t buffer[64];

    while (len) {

        uint32_t length = len < sizeof(buffer) ? len : sizeof(buffer);

        if (flash_read(flash_addr, buffer, length) != SUCCESS ||
            memcmp(buffer, p_ram_data, length) != 0) {

            return false;
        }

        p_ram_data += length;
        flash_addr += length;
        len -= length;
    }

    return true;
}

/// Erase a range, keeping the rest of the first and last sectors.
t_status flash_erase(uint32_t address, uint32_t len) {

    t_status result = SUCCESS;

    while (result == SUCCESS && len) {

        uint32_t offset = address & SECTOR_OFFSET_MASK;
        uint32_t length = SECTOR_LENGTH - offset;

        if (length > len) {
            length = len;
        }

        if (length == SECTOR_LENGTH) {
            result = _sector_erase(address);
        } else {
            result = _sector_modify(address - offset, offset, NULL, length);
        }

        address += length;
        len -= length;
    }

    return result;
}

void flash_unlock(void) {

    if (_write_enable() == SUCCESS) {

        _flash_command(FLASH_GANG_BLOCK_UNLOCK);
        _flash_wait();
    }
}

/*----- Static function implementations ------------------------------*/

static void _flash_transfer(const uint8_t *p_command, uint32_t command_length,
                            const uint8_t *p_tx, uint8_t *p_rx, uint32_t len) {

    dev_dsp_spi_acquire();

    per_spi_transaction(FLASH_SPI, FLASH_SPI_DATA_FORMAT, FLASH_SPI_CHIP_SELECT,
                        p_command, command_length, p_tx, p_rx, len);

    dev_dsp_spi_release();
}

static void _flash_command(uint8_t command) {

    _flash_transfer(&command, 1, NULL, NULL, 0);
}

static void _flash_command_address(uint8_t command, uint32_t address,
                                   const uint8_t *p_tx, uint8_t *p_rx,
                                   uint32_t len) {

    // 24 bit address, most significant byte first.
    uint8_t bytes[] = {command, address >> 16, address >> 8, address};

    _flash_transfer(bytes, sizeof(bytes), p_tx, p_rx, len);
}

static uint8_t _read_register(uint8_t command) {

    uint8_t value;

    _flash_transfer(&command, 1, NULL, &value, 1);

    return value;
}

/// Wait until flash is not writing or erasing.
static t_status _flash_wait(void) {

    t_delay_state timeout;

    delay_start(&timeout, FLASH_TIMEOUT_US);

    while (_read_register(FLASH_READ_STATUS) & WRITE_IN_PROGRESS) {

        if (delay_us(&timeout)) {
            return ERROR;
        }
    }

    return SUCCESS;
}

static t_status _write_enable(void) {

    if (_flash_wait() != SUCCESS) {
        return ERROR;
    }

    _flash_command(FLASH_WRITE_ENABLE);

    if (_read_register(FLASH_READ_STATUS) & WRITE_ENABLE_LATCH) {
        return SUCCESS;
    }

    return ERROR;
}

static t_status _sector_erase(uint32_t address) {

    if (_write_enable() != SUCCESS) {
        return ERROR;
    }

    _flash_command_address(FLASH_SECTOR_ERASE, address, NULL, NULL, 0);

    if (_flash_wait() != SUCCESS ||
        _read_register(FLASH_READ_SECURITY) & ERASE_FAIL) {

        return ERROR;
    }

    return SUCCESS;
}

static t_status _sector_program(uint32_t address, const uint8_t *p_src) {

    for (uint32_t i = 0; i < SECTOR_LENGTH; i += PAGE_LENGTH) {

        if (_write_enable() != SUCCESS) {
            return ERROR;
        }

        _flash_command_address(FLASH_PAGE_PROGRAM, address + i, p_src + i, NULL,
                               PAGE_LENGTH);

        if (_flash_wait() != SUCCESS ||
            _read_register(FLASH_READ_SECURITY) & PROGRAM_FAIL) {

            return ERROR;
        }
    }

    return SUCCESS;
}

/// Replace part of a sector, or set it to the erased state if no source.
static t_status _sector_modify(uint32_t address, uint32_t offset,
                               const uint8_t *p_src, uint32_t len) {

    if (flash_read(address, g_sector_buffer, SECTOR_LENGTH) != SUCCESS) {
        // Do not erase what could not be read.
        return ERROR;
    }

    if (p_src != NULL) {
        memcpy(g_sector_buffer + offset, p_src, len);
    } else {
        memset(g_sector_buffer + offset, 0xff, len);
    }

    if (_sector_erase(address) != SUCCESS) {
        return ERROR;
    }

    return _sector_program(address, g_sector_buffer);
}

/*----- End of file --------------------------------------------------*/
