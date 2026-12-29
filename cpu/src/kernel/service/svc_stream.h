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
 * @file    svc_stream.h
 *
 * @brief   Continuous reading and writing of files in SD card.
 *
 * Data goes straight between the card and a ring buffer, moved by DMA and
 * started by interrupts. FatFs is only used to open and close: the location of
 * the whole file is found when it is opened, and the space for a new one is
 * reserved in advance, so its tables are never read while streaming.
 *
 * Several streams can be active at the same time, along with FatFs and the
 * other functions in `svc_storage.h`. All must be called from the same task.
 */

#ifndef SVC_STREAM_H
#define SVC_STREAM_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ff.h"

#include "knl_sched.h"

#include "dev_sd.h"
#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

// Size of each transfer. Half of the smallest buffer.
#define STREAM_CHUNK (32 * 1024)

// Pieces in which a file can be divided. New ones only have more than one if
// the card is almost full.
#define STREAM_FRAGMENTS 256

/*----- Typedefs -----------------------------------------------------*/

/// Fields are private, use the functions.
typedef struct {

    FIL file;
    DWORD map[2 + 2 * STREAM_FRAGMENTS];

    t_sd_request request;

    uint8_t *buffer;
    uint32_t size;

    bool write;
    uint32_t length; ///< Of the file, or reserved for it.

    // Positions in the file. Each one is only changed from one side.
    volatile uint32_t card;
    volatile uint32_t user;

    // Fragment which has `card`, and where it starts.
    uint32_t fragment;
    uint32_t fragment_start;

    volatile bool busy;
    volatile bool flush;
    volatile bool failed;

    t_knl_event idle; ///< Nothing in progress.

} t_stream;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

/// Open a file and start reading from `offset`. Buffer must be aligned to 32
/// bytes, and its size a power of 2 of at least two chunks. More size allows
/// for longer pauses of the card.
t_status svc_stream_open(t_stream *stream, const char *path, uint32_t offset,
                         void *buffer, uint32_t size);

/// Create a file with room for `reserve` bytes. It replaces any other.
t_status svc_stream_create(t_stream *stream, const char *path,
                           uint32_t reserve, void *buffer, uint32_t size);

/// Bytes ready to read, or free to write.
uint32_t svc_stream_available(const t_stream *stream);

/// Get access to the buffer. Returns how many bytes there are together, which
/// can be less than those available.
uint32_t svc_stream_peek(const t_stream *stream, void **data);

/// Release bytes that were read, or send those written, after `peek`.
void svc_stream_advance(t_stream *stream, uint32_t count);

/// Copy to or from the buffer. Return how many bytes were possible.
uint32_t svc_stream_read(t_stream *stream, void *data, uint32_t count);
uint32_t svc_stream_write(t_stream *stream, const void *data, uint32_t count);

/// Bytes read or written by the user since the start of the file.
uint32_t svc_stream_position(const t_stream *stream);

/// True when there is nothing left to read, or no more room to write.
bool svc_stream_end(const t_stream *stream);

/// True if the card failed. Only `close` is useful after this.
bool svc_stream_failed(const t_stream *stream);

/// Finish and close. Waits for what is still in the buffer, and gives back the
/// space that was not used. If `header` is not NULL it replaces the start of
/// the file, for formats that need to know the final length.
t_status svc_stream_close(t_stream *stream, const void *header,
                          uint32_t header_length);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
