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
 * @file    rtos_stream.c
 *
 * @brief   Stream and message buffers.
 *
 * Writer only changes `head` and reader only changes `tail`, so data is copied
 * with interrupts enabled.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rtos_internal.h"

#include "message_buffer.h"
#include "stream_buffer.h"

/*----- Macros -------------------------------------------------------*/

// Each message goes after its length.
#define LENGTH_SIZE sizeof(uint32_t)

/*----- Typedefs -----------------------------------------------------*/

typedef struct StreamBufferDef_t {
    uint8_t *storage;
    size_t size; ///< One more than what it can hold.
    volatile size_t head;
    volatile size_t tail;
    size_t trigger;
    size_t least; ///< Nothing can be read if there is not more than this.
    t_task *volatile reader; ///< Waiting for data.
    t_task *volatile writer; ///< Waiting for space.
    bool is_message;
    bool own_memory;
} t_stream_buffer;

RTOS_STATIC_CHECK(StaticStreamBuffer_t, t_stream_buffer);

/*----- Static variable definitions ----------------------------------*/

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static size_t _put(t_stream_buffer *stream, size_t position, const void *data,
                   size_t length);
static size_t _get(const t_stream_buffer *stream, size_t position, void *data,
                   size_t length);
static size_t _write(t_stream_buffer *stream, const void *data, size_t length,
                     size_t needed);
static size_t _read(t_stream_buffer *stream, void *data, size_t length);
static void _tell_reader(t_stream_buffer *stream, BaseType_t *woken);
static void _tell_writer(t_stream_buffer *stream, BaseType_t *woken);
static BaseType_t _tell(t_task *volatile *waiting, BaseType_t *woken);

/*----- Extern function implementations ------------------------------*/

StreamBufferHandle_t xStreamBufferGenericCreate(size_t size, size_t trigger,
                                                BaseType_t type) {

    // Another byte, so that full and empty are different.
    t_stream_buffer *stream = pvPortMalloc(sizeof(*stream) + size + 1);

    if (stream != NULL) {
        xStreamBufferGenericCreateStatic(size + 1, trigger, type,
                                         (uint8_t *)(stream + 1),
                                         (StaticStreamBuffer_t *)stream);
        stream->own_memory = true;
    }

    return stream;
}

StreamBufferHandle_t
xStreamBufferGenericCreateStatic(size_t size, size_t trigger,
                                 BaseType_t type, uint8_t *storage,
                                 StaticStreamBuffer_t *buffer) {

    t_stream_buffer *stream = (t_stream_buffer *)buffer;

    configASSERT(trigger <= size && size > (type == sbTYPE_MESSAGE_BUFFER ? LENGTH_SIZE : 1));

    memset(stream, 0, sizeof(*stream));

    stream->storage = storage;
    stream->size = size;
    stream->trigger = trigger ? trigger : 1;
    stream->is_message = type == sbTYPE_MESSAGE_BUFFER;

    if (type == sbTYPE_MESSAGE_BUFFER) {
        stream->least = LENGTH_SIZE;

    } else if (type == sbTYPE_STREAM_BATCHING_BUFFER) {
        stream->least = stream->trigger;
    }

    return stream;
}

void vStreamBufferDelete(StreamBufferHandle_t stream) {

    if (stream->own_memory) {
        vPortFree(stream);
    }
}

BaseType_t xStreamBufferGetStaticBuffers(StreamBufferHandle_t stream,
                                         uint8_t **storage,
                                         StaticStreamBuffer_t **buffer) {

    if (stream->own_memory) {
        return pdFALSE;
    }

    *storage = stream->storage;
    *buffer = (StaticStreamBuffer_t *)stream;

    return pdTRUE;
}

/// Waits for space for all of it, but writes a part if time runs out. For
/// messages it is all or nothing.
size_t xStreamBufferSend(StreamBufferHandle_t stream, const void *data,
                         size_t length, TickType_t ticks) {

    size_t needed = length;
    size_t capacity = stream->size - 1;
    TickType_t start = xTaskGetTickCount();
    TickType_t remaining = ticks;

    if (stream->is_message) {

        needed += LENGTH_SIZE;

        if (needed > capacity || needed < length) {
            return 0; // It will never fit.
        }
    } else if (needed > capacity) {
        needed = capacity;
    }

    while (remaining) {

        uint32_t state = arm_irq_save();

        if (xStreamBufferSpacesAvailable(stream) >= needed) {
            arm_irq_restore(state);
            break;
        }

        configASSERT(stream->writer == NULL);

        stream->writer = g_rtos_current;
        rtos_wait(NULL, false, remaining);
        stream->writer = NULL;

        remaining = rtos_remaining(start, ticks);

        arm_irq_restore(state);
    }

    size_t done = _write(stream, data, length, needed);

    if (done) {
        _tell_reader(stream, NULL);
    }

    return done;
}

size_t xStreamBufferSendFromISR(StreamBufferHandle_t stream, const void *data,
                                size_t length, BaseType_t *woken) {

    size_t needed = length + (stream->is_message ? LENGTH_SIZE : 0);
    size_t done = _write(stream, data, length, needed);

    if (done) {
        _tell_reader(stream, woken);
    }

    return done;
}

/// Waits once if there is not enough. Then returns what there is.
size_t xStreamBufferReceive(StreamBufferHandle_t stream, void *data,
                            size_t length, TickType_t ticks) {

    if (ticks) {

        uint32_t state = arm_irq_save();

        if (xStreamBufferBytesAvailable(stream) <= stream->least) {

            configASSERT(stream->reader == NULL);

            stream->reader = g_rtos_current;
            rtos_wait(NULL, false, ticks);
            stream->reader = NULL;
        }

        arm_irq_restore(state);
    }

    size_t done = _read(stream, data, length);

    if (done) {
        _tell_writer(stream, NULL);
    }

    return done;
}

size_t xStreamBufferReceiveFromISR(StreamBufferHandle_t stream, void *data,
                                   size_t length, BaseType_t *woken) {

    size_t done = _read(stream, data, length);

    if (done) {
        _tell_writer(stream, woken);
    }

    return done;
}

BaseType_t xStreamBufferSendCompletedFromISR(StreamBufferHandle_t stream,
                                             BaseType_t *woken) {

    return _tell(&stream->reader, woken);
}

BaseType_t xStreamBufferReceiveCompletedFromISR(StreamBufferHandle_t stream,
                                                BaseType_t *woken) {

    return _tell(&stream->writer, woken);
}

BaseType_t xStreamBufferReset(StreamBufferHandle_t stream) {

    BaseType_t result = pdFAIL;
    uint32_t state = arm_irq_save();

    if (stream->reader == NULL && stream->writer == NULL) {
        stream->head = 0;
        stream->tail = 0;
        result = pdPASS;
    }

    arm_irq_restore(state);

    return result;
}

BaseType_t xStreamBufferResetFromISR(StreamBufferHandle_t stream) {

    return xStreamBufferReset(stream);
}

BaseType_t xStreamBufferIsFull(StreamBufferHandle_t stream) {

    size_t least = stream->is_message ? LENGTH_SIZE : 0;

    return xStreamBufferSpacesAvailable(stream) <= least ? pdTRUE : pdFALSE;
}

BaseType_t xStreamBufferIsEmpty(StreamBufferHandle_t stream) {

    return stream->head == stream->tail ? pdTRUE : pdFALSE;
}

size_t xStreamBufferSpacesAvailable(StreamBufferHandle_t stream) {

    return stream->size - 1 - xStreamBufferBytesAvailable(stream);
}

size_t xStreamBufferBytesAvailable(StreamBufferHandle_t stream) {

    size_t head = stream->head;
    size_t tail = stream->tail;

    return head >= tail ? head - tail : head + stream->size - tail;
}

BaseType_t xStreamBufferSetTriggerLevel(StreamBufferHandle_t stream,
                                        size_t trigger) {

    if (trigger >= stream->size) {
        return pdFALSE;
    }

    stream->trigger = trigger ? trigger : 1;

    return pdTRUE;
}

size_t xStreamBufferNextMessageLengthBytes(StreamBufferHandle_t stream) {

    uint32_t length = 0;

    if (stream->is_message && xStreamBufferBytesAvailable(stream)) {
        _get(stream, stream->tail, &length, LENGTH_SIZE);
    }

    return length;
}

/*----- Static function implementations ------------------------------*/

/// Returns the position after the data.
static size_t _put(t_stream_buffer *stream, size_t position, const void *data,
                   size_t length) {

    size_t first = stream->size - position;

    if (length < first) {
        memcpy(stream->storage + position, data, length);
        return position + length;
    }

    memcpy(stream->storage + position, data, first);
    memcpy(stream->storage, (const uint8_t *)data + first, length - first);

    return length - first;
}

static size_t _get(const t_stream_buffer *stream, size_t position, void *data,
                   size_t length) {

    size_t first = stream->size - position;

    if (length < first) {
        memcpy(data, stream->storage + position, length);
        return position + length;
    }

    memcpy(data, stream->storage + position, first);
    memcpy((uint8_t *)data + first, stream->storage, length - first);

    return length - first;
}

static size_t _write(t_stream_buffer *stream, const void *data, size_t length,
                     size_t needed) {

    size_t space = xStreamBufferSpacesAvailable(stream);
    size_t position = stream->head;

    if (stream->is_message) {

        uint32_t header = length;

        if (space < needed || length == 0) {
            return 0;
        }
        position = _put(stream, position, &header, LENGTH_SIZE);

    } else if (length > space) {
        length = space;
    }

    if (length) {
        position = _put(stream, position, data, length);
    }

    // Reader must not see it before the data.
    portMEMORY_BARRIER();
    stream->head = position;

    return length;
}

static size_t _read(t_stream_buffer *stream, void *data, size_t length) {

    size_t available = xStreamBufferBytesAvailable(stream);
    size_t position = stream->tail;

    if (available <= stream->least) {
        return 0;
    }

    if (stream->is_message) {

        uint32_t next;

        position = _get(stream, position, &next, LENGTH_SIZE);

        if (next > length) {
            return 0; // It stays there.
        }
        length = next;

    } else if (length > available) {
        length = available;
    }

    if (length) {
        position = _get(stream, position, data, length);
    }

    portMEMORY_BARRIER();
    stream->tail = position;

    return length;
}

static void _tell_reader(t_stream_buffer *stream, BaseType_t *woken) {

    size_t available = xStreamBufferBytesAvailable(stream);

    if (available >= stream->trigger && available > stream->least) {
        _tell(&stream->reader, woken);
    }
}

static void _tell_writer(t_stream_buffer *stream, BaseType_t *woken) {

    _tell(&stream->writer, woken);
}

static BaseType_t _tell(t_task *volatile *waiting, BaseType_t *woken) {

    uint32_t state = arm_irq_save();
    t_task *task = *waiting;

    if (task != NULL) {

        *waiting = NULL;

        // It may be suspended, then it looks by itself when it continues. Or
        // ready, if time has just run out.
        if (task->status == eBlocked) {
            rtos_wake(task);
        }
        if (task->status == eReady) {
            rtos_set_woken(task, woken);
        }
    }

    rtos_exit(state);

    return task != NULL ? pdTRUE : pdFALSE;
}

/*----- End of file --------------------------------------------------*/
