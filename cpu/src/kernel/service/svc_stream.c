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
 * @file    svc_stream.c
 *
 * @brief   Continuous reading and writing of files in SD card.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ff.h"

#include "ft_arm.h"

#include "knl_sched.h"

#include "dev_sd.h"

#include "svc_stream.h"

/*----- Macros -------------------------------------------------------*/

#define BLOCK_MASK (SD_BLOCK_SIZE - 1)
#define CHUNK_MASK (STREAM_CHUNK - 1)

// Limit of FAT, in whole blocks.
#define FILE_SIZE_MAX (0xffffffff & ~BLOCK_MASK)

#define MIN(a, b) ((a) < (b) ? (a) : (b))

/*----- Typedefs -----------------------------------------------------*/

typedef char t_stream_chunk_check
    [STREAM_CHUNK <= SD_REQUEST_BLOCKS * SD_BLOCK_SIZE ? 1 : -1];

/*----- Static variable definitions ----------------------------------*/

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static t_status _prepare(t_stream *stream, void *buffer, uint32_t size);
static FRESULT _reserve(FIL *file, uint32_t length);
static t_status _find_fragments(t_stream *stream);
static uint32_t _locate(t_stream *stream, uint32_t *count);
static void _next(t_stream *stream);
static void _callback(void *context, t_status status);
static void _wait(t_stream *stream);

/*----- Extern function implementations ------------------------------*/

t_status svc_stream_open(t_stream *stream, const char *path, uint32_t offset,
                         void *buffer, uint32_t size) {

    if (_prepare(stream, buffer, size) != SUCCESS ||
        f_open(&stream->file, path, FA_READ) != FR_OK) {
        return ERROR;
    }

    stream->length = f_size(&stream->file);

    if (offset > stream->length || _find_fragments(stream) != SUCCESS) {
        f_close(&stream->file);
        return ERROR;
    }

    stream->user = offset;
    stream->card = offset & ~BLOCK_MASK;

    // From here it only has lines which were read, and those are dropped as
    // soon as they are used. Interrupts never have to care about cache.
    arm_dcache_clean_inv(buffer, size);

    _next(stream);

    return SUCCESS;
}

t_status svc_stream_create(t_stream *stream, const char *path,
                           uint32_t reserve, void *buffer, uint32_t size) {

    if (reserve == 0 || reserve > FILE_SIZE_MAX || _prepare(stream, buffer, size) != SUCCESS ||
        f_open(&stream->file, path, FA_READ | FA_WRITE | FA_CREATE_ALWAYS) !=
            FR_OK) {
        return ERROR;
    }

    stream->write = true;

    // Its entry is written now, so what was recorded is not lost if power
    // fails. The file will be longer than it should.
    // Whole blocks, or FatFs would read the last one and keep it.
    if (_reserve(&stream->file, (reserve + BLOCK_MASK) & ~BLOCK_MASK) !=
            FR_OK ||
        f_sync(&stream->file) != FR_OK || _find_fragments(stream) != SUCCESS) {

        f_close(&stream->file);
        f_unlink(path);
        return ERROR;
    }

    stream->length = reserve;

    return SUCCESS;
}

uint32_t svc_stream_available(const t_stream *stream) {

    uint32_t card = stream->card;

    if (stream->write) {

        uint32_t room = stream->size - (stream->user - card);

        return MIN(room, stream->length - stream->user);
    }

    // Last block has more than the file.
    card = MIN(card, stream->length);

    return card > stream->user ? card - stream->user : 0;
}

uint32_t svc_stream_peek(const t_stream *stream, void **data) {

    uint32_t index = stream->user & (stream->size - 1);
    uint32_t available = svc_stream_available(stream);

    *data = stream->buffer + index;

    return MIN(available, stream->size - index);
}

void svc_stream_advance(t_stream *stream, uint32_t count) {

    uint32_t index = stream->user & (stream->size - 1);

    if (stream->write) {
        arm_dcache_clean(stream->buffer + index, count);

    } else {
        // Lines which were completely read. They have no changes to lose.
        uint32_t offset = index & (ARM_CACHE_LINE - 1);

        arm_dcache_inv(stream->buffer + index - offset,
                       (offset + count) & ~(ARM_CACHE_LINE - 1));
    }

    stream->user += count;

    _next(stream);
}

uint32_t svc_stream_read(t_stream *stream, void *data, uint32_t count) {

    uint8_t *p = data;
    uint32_t done = 0;

    while (done < count) {

        void *source;
        uint32_t part = MIN(svc_stream_peek(stream, &source), count - done);

        if (part == 0) {
            break;
        }

        memcpy(p + done, source, part);
        svc_stream_advance(stream, part);

        done += part;
    }

    return done;
}

uint32_t svc_stream_write(t_stream *stream, const void *data, uint32_t count) {

    const uint8_t *p = data;
    uint32_t done = 0;

    while (done < count) {

        void *target;
        uint32_t part = MIN(svc_stream_peek(stream, &target), count - done);

        if (part == 0) {
            break;
        }

        memcpy(target, p + done, part);
        svc_stream_advance(stream, part);

        done += part;
    }

    return done;
}

uint32_t svc_stream_position(const t_stream *stream) { return stream->user; }

bool svc_stream_end(const t_stream *stream) {

    return stream->user >= stream->length;
}

bool svc_stream_failed(const t_stream *stream) { return stream->failed; }

t_status svc_stream_close(t_stream *stream, const void *header,
                          uint32_t header_length) {

    FIL *file = &stream->file;
    UINT done;

    if (!stream->write) {
        stream->flush = true; // Do not start more.
        _wait(stream);

        return f_close(file) == FR_OK && !stream->failed ? SUCCESS : ERROR;
    }

    // Complete the last block with zeros.
    uint32_t index = stream->user & (stream->size - 1);
    uint32_t rest = -index & BLOCK_MASK;

    memset(stream->buffer + index, 0, rest);
    arm_dcache_clean(stream->buffer + index, rest);

    stream->flush = true;
    _next(stream);
    _wait(stream);

    // FatFs did not see any of the data, it only has to change the length.
    // If the card failed, keep what was written before.
    uint32_t length = MIN(stream->user, stream->card);

    bool complete = f_lseek(file, length) == FR_OK && f_truncate(file) == FR_OK;

    if (complete && header != NULL && header_length <= length) {
        complete = f_lseek(file, 0) == FR_OK &&
                   f_write(file, header, header_length, &done) == FR_OK &&
                   done == header_length;
    }

    complete = f_close(file) == FR_OK && complete;

    return complete && !stream->failed ? SUCCESS : ERROR;
}

/*----- Static function implementations ------------------------------*/

static t_status _prepare(t_stream *stream, void *buffer, uint32_t size) {

    if ((uintptr_t)buffer & (ARM_CACHE_LINE - 1) || size & (size - 1) ||
        size < 2 * STREAM_CHUNK) {
        return ERROR;
    }

    memset(stream, 0, sizeof(*stream));

    stream->buffer = buffer;
    stream->size = size;

    stream->request.callback = _callback;
    stream->request.context = stream;
    stream->request.coherent = true;

    return SUCCESS;
}

/// Allocate space without writing in it. In one piece if there is any.
static FRESULT _reserve(FIL *file, uint32_t length) {

    FRESULT result = f_expand(file, length, 1);

    if (result == FR_DENIED) {

        // Moving past the end takes free clusters from anywhere.
        result = f_lseek(file, length);

        if (result == FR_OK && f_tell(file) != length) {
            result = FR_DENIED; // Card is full.
        }
    }

    return result;
}

static t_status _find_fragments(t_stream *stream) {

    FIL *file = &stream->file;

    stream->map[0] = sizeof(stream->map) / sizeof(stream->map[0]);
    file->cltbl = stream->map;

    if (f_lseek(file, CREATE_LINKMAP) != FR_OK) {
        return ERROR;
    }

    // First is the length of the table, then pairs of count and first cluster.
    stream->fragment = 1;
    stream->fragment_start = 0;

    return SUCCESS;
}

/// Block in the card for `card`, and how many follow it. Only moves forward.
static uint32_t _locate(t_stream *stream, uint32_t *count) {

    const FATFS *fs = stream->file.obj.fs;
    const DWORD *fragment = &stream->map[stream->fragment];

    uint32_t position = stream->card / SD_BLOCK_SIZE;

    while (fragment[0] != 0) {

        uint32_t blocks = fragment[0] * fs->csize;
        uint32_t offset = position - stream->fragment_start;

        if (offset < blocks) {
            *count = blocks - offset;
            return fs->database + (fragment[1] - 2) * fs->csize + offset;
        }

        stream->fragment_start += blocks;
        stream->fragment += 2;
        fragment += 2;
    }

    *count = 0;
    return 0;
}

/// Start next transfer if there is data or space for it. Called from both the
/// user and the interrupt.
static void _next(t_stream *stream) {

    uint32_t state = arm_irq_save();

    uint32_t card = stream->card;
    uint32_t to_boundary = STREAM_CHUNK - (card & CHUNK_MASK);
    uint32_t length = 0;

    if (stream->busy || stream->failed) {
        // Callback will continue, or nobody.

    } else if (stream->write) {

        uint32_t pending = stream->user > card ? stream->user - card : 0;

        if (pending >= to_boundary) {
            length = to_boundary;
        } else if (stream->flush) {
            length = (pending + BLOCK_MASK) & ~BLOCK_MASK;
        }

    } else if (!stream->flush && card < stream->length) {

        uint32_t rest = (stream->length - card + BLOCK_MASK) & ~BLOCK_MASK;
        uint32_t wanted = MIN(rest, to_boundary);

        // A block partially read is still in use.
        uint32_t used = card - (stream->user & ~BLOCK_MASK);

        if (stream->size - used >= wanted) {
            length = wanted;
        }
    }

    if (length) {

        uint32_t count;
        uint32_t block = _locate(stream, &count);

        stream->request.block = block;
        stream->request.count = MIN(count, length / SD_BLOCK_SIZE);
        stream->request.buffer = stream->buffer + (card & (stream->size - 1));
        stream->request.write = stream->write;

        stream->busy = true;

        if (dev_sd_submit(&stream->request) != SUCCESS) {
            stream->failed = true;
            stream->busy = false;
        }
    }

    arm_irq_restore(state);
}

static void _callback(void *context, t_status status) {

    t_stream *stream = context;

    if (status == SUCCESS) {
        stream->card += stream->request.count * SD_BLOCK_SIZE;
    } else {
        stream->failed = true;
    }

    stream->busy = false;

    _next(stream);

    if (!stream->busy) {
        knl_set(&stream->idle);
    }
}

/// Until there is nothing in progress. Never for ever, driver has time outs.
static void _wait(t_stream *stream) {

    while (dev_sd_task(), stream->busy) {
        knl_wait(&stream->idle, 1);
    }
}

/*----- End of file --------------------------------------------------*/
