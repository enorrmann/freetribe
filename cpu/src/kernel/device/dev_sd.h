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
 * @file    dev_sd.h
 *
 * @brief   Public API for SD card.
 */

#ifndef DEV_SD_H
#define DEV_SD_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

#define SD_BLOCK_SIZE 512

// Longest request. Others wait in the queue while it is transferred, 3.5 ms
// at full speed.
#define SD_REQUEST_BLOCKS 128

// Errors that are remembered.
#define SD_ERRORS 16

/*----- Typedefs -----------------------------------------------------*/

typedef struct {
    uint32_t blocks;    ///< Capacity, in blocks of 512 bytes.
    uint32_t clock;     ///< Current clock, Hz.
    uint32_t retries;   ///< Transfers which had to be repeated.
    uint32_t slowdowns; ///< Times the clock was reduced after errors.
    bool high_speed;    ///< Card accepted high speed mode.
    bool high_capacity; ///< SDHC or SDXC.
} t_sd_info;

/// Something that went wrong, even if it was solved later.
typedef struct {
    uint32_t block;     ///< First of the request.
    uint32_t count;     ///< Blocks of the request, 0 while identifying.
    uint32_t clock;     ///< Hz.
    uint32_t events;    ///< MMCST0 of the controller, 0 if nothing happened.
    uint32_t card;      ///< Status that the card gave next, 0 if none.
    uint16_t left;      ///< Blocks not transferred.
    uint16_t answer_ms; ///< Until the card was ready again, or given up.
    uint8_t command;    ///< The one which failed.
    bool lost;          ///< Card did not come back.
    bool inserted;      ///< Switch of the socket, after that.
} t_sd_error;

/// One transfer in the queue. Must exist until `done` is true.
typedef struct t_sd_request {

    uint32_t block;
    void *buffer;   ///< Aligned to 32 bytes to read, to 4 bytes to write.
    uint32_t count; ///< Blocks, up to SD_REQUEST_BLOCKS.
    bool write;
    bool coherent; ///< Caller already took care of the cache.

    /// Optional, called when it ends. Usually from interrupt.
    void (*callback)(void *context, t_status status);
    void *context;

    // Set by driver.
    volatile bool done;
    volatile t_status status;
    struct t_sd_request *next;

} t_sd_request;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

/// Identify card and choose the fastest mode. Can take up to one second.
t_status dev_sd_init(void);

/// False until initialised, or after the card stops answering.
bool dev_sd_ready(void);

/// Switches of the socket. They say nothing about the card itself.
bool dev_sd_inserted(void);
bool dev_sd_protected(void);

/// Any address and alignment is valid for buffers. Those aligned to 32 bytes
/// are faster, since the card writes directly to them.
t_status dev_sd_read(uint32_t block, void *buffer, uint32_t count);
t_status dev_sd_write(uint32_t block, const void *buffer, uint32_t count);

/// Add a transfer to the queue and return. They are made in order, moved by
/// DMA and started from interrupts. Can be called from the callback.
t_status dev_sd_submit(t_sd_request *request);

/// Repeats transfers that failed and handles cards that take long. Must be
/// called regularly, outside of interrupts, while there are requests.
void dev_sd_task(void);

/// Error if anything written may not be in flash memory of the card.
t_status dev_sd_sync(void);

void dev_sd_info(t_sd_info *info);

/// Errors since power on, of all cards. The last SD_ERRORS can be read, first
/// one is 0.
uint32_t dev_sd_error_count(void);
void dev_sd_error(uint32_t index, t_sd_error *error);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
