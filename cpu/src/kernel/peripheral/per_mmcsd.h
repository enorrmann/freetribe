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
 * @file    per_mmcsd.h
 *
 * @brief   Public API for MMC/SD controller driver.
 */

#ifndef PER_MMCSD_H
#define PER_MMCSD_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

#define MMCSD_BLOCK_SIZE 512

// CCNT of the DMA channel has 16 bits and counts groups of 64 bytes.
#define MMCSD_BLOCKS_MAX 4096

/*----- Typedefs -----------------------------------------------------*/

typedef enum {
    MMCSD_RESPONSE_NONE = 0x000,
    MMCSD_RESPONSE_R1 = 0x200,  // Also R4, R5, R6 and R7.
    MMCSD_RESPONSE_R1B = 0x300, // Card holds DAT0 low while busy.
    MMCSD_RESPONSE_R2 = 0x400,  // 136 bits.
    MMCSD_RESPONSE_R3 = 0x600,  // Without CRC.
} t_mmcsd_response;

typedef enum {
    MMCSD_OK,
    MMCSD_TIMEOUT, // Card did not answer.
    MMCSD_CRC,     // Bus is too fast, or card was removed.
    MMCSD_FAILED,  // Controller or DMA did not finish.
} t_mmcsd_status;

/// Command which transfers data.
typedef struct {
    uint8_t index;
    uint32_t argument;
    void *buffer; ///< Aligned to 32 bytes to read, to 4 bytes to write.
    uint32_t block_size;
    uint32_t blocks;
    bool write;
    bool coherent;   ///< Caller already took care of the cache.
    bool early_stop; ///< Finish a write before the card confirms it.
} t_mmcsd_data;

/// What the controller saw in the last operation.
typedef struct {
    uint32_t events; ///< Collected from MMCST0.
    uint16_t left;   ///< Blocks that were not transferred.
    uint8_t command; ///< Index.
} t_mmcsd_details;

/// Called from interrupt.
typedef void (*t_mmcsd_callback)(t_mmcsd_status status);

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

void per_mmcsd_init(void);

/// Times that the controller told the end of a busy card, see
/// `per_mmcsd_poll`. Zero after a few writes means that it never does.
uint32_t per_mmcsd_busy_events(void);

/// Clock never exceeds `freq`. Returns the actual one.
uint32_t per_mmcsd_set_clock(uint32_t freq);

void per_mmcsd_set_width(bool four_bits);

/// Send 80 clock cycles before the next command, needed after power on.
void per_mmcsd_wake(void);

/// Start a command and return. One operation at a time.
void per_mmcsd_command_start(uint8_t index, uint32_t argument,
                             t_mmcsd_response type, t_mmcsd_callback callback);

/// Start a command with data and return.
t_status per_mmcsd_data_start(const t_mmcsd_data *data,
                              t_mmcsd_callback callback);

/// Last response, except R2.
uint32_t per_mmcsd_response(void);

/// Finish an operation whose last event may never arrive. Call now and then
/// from outside of interrupts while there is something started.
void per_mmcsd_poll(void);

/// Forget the operation in progress, without calling back.
void per_mmcsd_abort(void);

/// To know why an operation failed. Not after aborting it.
void per_mmcsd_details(t_mmcsd_details *details);

/// True if a write that did not finish had already sent all of its data.
bool per_mmcsd_data_sent(void);

/// Send a command and wait. Response is 4 words for R2 with the most
/// significant first, 1 for others.
t_mmcsd_status per_mmcsd_command(uint8_t index, uint32_t argument,
                                 t_mmcsd_response type, uint32_t *response);

/// Send a command with data and wait.
t_mmcsd_status per_mmcsd_data(const t_mmcsd_data *data);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
