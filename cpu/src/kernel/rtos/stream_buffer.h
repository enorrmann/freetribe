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
 * @file    stream_buffer.h
 *
 * @brief   Bytes from one task or interrupt to another. Interface of FreeRTOS.
 *
 * Only one can write, and only one can read.
 */

#ifndef STREAM_BUFFER_H
#define STREAM_BUFFER_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include "FreeRTOS.h"

#include "task.h"

/*----- Macros -------------------------------------------------------*/

#define sbTYPE_STREAM_BUFFER ((BaseType_t)0)
#define sbTYPE_MESSAGE_BUFFER ((BaseType_t)1)
#define sbTYPE_STREAM_BATCHING_BUFFER ((BaseType_t)2)

#define xStreamBufferCreate(size, trigger)                                     \
    xStreamBufferGenericCreate((size), (trigger), sbTYPE_STREAM_BUFFER)
#define xStreamBufferCreateStatic(size, trigger, storage, buffer)              \
    xStreamBufferGenericCreateStatic((size), (trigger), sbTYPE_STREAM_BUFFER,  \
                                     (storage), (buffer))

/// Reader gets nothing until there is more than `trigger`.
#define xStreamBatchingBufferCreate(size, trigger)                             \
    xStreamBufferGenericCreate((size), (trigger), sbTYPE_STREAM_BATCHING_BUFFER)
#define xStreamBatchingBufferCreateStatic(size, trigger, storage, buffer)      \
    xStreamBufferGenericCreateStatic((size), (trigger),                        \
                                     sbTYPE_STREAM_BATCHING_BUFFER, (storage), \
                                     (buffer))

/*----- Typedefs -----------------------------------------------------*/

struct StreamBufferDef_t;
typedef struct StreamBufferDef_t *StreamBufferHandle_t;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

StreamBufferHandle_t xStreamBufferGenericCreate(size_t size, size_t trigger,
                                                BaseType_t type);

/// Can hold one byte less than the size of its storage.
StreamBufferHandle_t
xStreamBufferGenericCreateStatic(size_t size, size_t trigger,
                                 BaseType_t type, uint8_t *storage,
                                 StaticStreamBuffer_t *buffer);
BaseType_t xStreamBufferGetStaticBuffers(StreamBufferHandle_t stream,
                                         uint8_t **storage,
                                         StaticStreamBuffer_t **buffer);
void vStreamBufferDelete(StreamBufferHandle_t stream);

size_t xStreamBufferSend(StreamBufferHandle_t stream, const void *data,
                         size_t length, TickType_t ticks);
size_t xStreamBufferSendFromISR(StreamBufferHandle_t stream, const void *data,
                                size_t length, BaseType_t *woken);
size_t xStreamBufferReceive(StreamBufferHandle_t stream, void *data,
                            size_t length, TickType_t ticks);
size_t xStreamBufferReceiveFromISR(StreamBufferHandle_t stream, void *data,
                                   size_t length, BaseType_t *woken);

/// For drivers which change the data by themselves.
BaseType_t xStreamBufferSendCompletedFromISR(StreamBufferHandle_t stream,
                                             BaseType_t *woken);
BaseType_t xStreamBufferReceiveCompletedFromISR(StreamBufferHandle_t stream,
                                                BaseType_t *woken);

BaseType_t xStreamBufferReset(StreamBufferHandle_t stream);
BaseType_t xStreamBufferResetFromISR(StreamBufferHandle_t stream);
BaseType_t xStreamBufferIsFull(StreamBufferHandle_t stream);
BaseType_t xStreamBufferIsEmpty(StreamBufferHandle_t stream);
size_t xStreamBufferSpacesAvailable(StreamBufferHandle_t stream);
size_t xStreamBufferBytesAvailable(StreamBufferHandle_t stream);
BaseType_t xStreamBufferSetTriggerLevel(StreamBufferHandle_t stream,
                                        size_t trigger);
size_t xStreamBufferNextMessageLengthBytes(StreamBufferHandle_t stream);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
