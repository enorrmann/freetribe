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
 * @file    message_buffer.h
 *
 * @brief   Messages of any length. Interface of FreeRTOS.
 */

#ifndef FREERTOS_MESSAGE_BUFFER_H
#define FREERTOS_MESSAGE_BUFFER_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include "stream_buffer.h"

/*----- Macros -------------------------------------------------------*/

#define xMessageBufferCreate(size)                                             \
    ((MessageBufferHandle_t)xStreamBufferGenericCreate((size), 0, sbTYPE_MESSAGE_BUFFER))
#define xMessageBufferCreateStatic(size, storage, buffer)                      \
    ((MessageBufferHandle_t)xStreamBufferGenericCreateStatic(                  \
        (size), 0, sbTYPE_MESSAGE_BUFFER, (storage), (buffer)))
#define xMessageBufferSend(message, data, length, ticks)                       \
    xStreamBufferSend((message), (data), (length), (ticks))
#define xMessageBufferSendFromISR(message, data, length, woken)                \
    xStreamBufferSendFromISR((message), (data), (length), (woken))
#define xMessageBufferReceive(message, data, length, ticks)                    \
    xStreamBufferReceive((message), (data), (length), (ticks))
#define xMessageBufferReceiveFromISR(message, data, length, woken)             \
    xStreamBufferReceiveFromISR((message), (data), (length), (woken))
#define vMessageBufferDelete(message) vStreamBufferDelete(message)
#define xMessageBufferIsFull(message) xStreamBufferIsFull(message)
#define xMessageBufferIsEmpty(message) xStreamBufferIsEmpty(message)
#define xMessageBufferReset(message) xStreamBufferReset(message)
#define xMessageBufferResetFromISR(message) xStreamBufferResetFromISR(message)
#define xMessageBufferSendCompletedFromISR(message, woken)                     \
    xStreamBufferSendCompletedFromISR((message), (woken))
#define xMessageBufferReceiveCompletedFromISR(message, woken)                  \
    xStreamBufferReceiveCompletedFromISR((message), (woken))
#define xMessageBufferGetStaticBuffers(message, storage, buffer)               \
    xStreamBufferGetStaticBuffers((message), (storage), (buffer))
#define xMessageBufferSpaceAvailable(message)                                  \
    xStreamBufferSpacesAvailable(message)
#define xMessageBufferSpacesAvailable(message)                                 \
    xStreamBufferSpacesAvailable(message)
#define xMessageBufferNextLengthBytes(message)                                 \
    xStreamBufferNextMessageLengthBytes(message)

/*----- Typedefs -----------------------------------------------------*/

typedef StreamBufferHandle_t MessageBufferHandle_t;

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
