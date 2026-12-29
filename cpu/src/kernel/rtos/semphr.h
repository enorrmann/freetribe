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
 * @file    semphr.h
 *
 * @brief   Semaphores and mutexes. Interface of FreeRTOS.
 */

#ifndef SEMAPHORE_H
#define SEMAPHORE_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include "queue.h"

/*----- Macros -------------------------------------------------------*/

#define semGIVE_BLOCK_TIME ((TickType_t)0U)

#define xSemaphoreCreateBinary()                                               \
    xQueueGenericCreate(1, 0, queueQUEUE_TYPE_BINARY_SEMAPHORE)
#define xSemaphoreCreateBinaryStatic(buffer)                                   \
    xQueueGenericCreateStatic(1, 0, NULL, (buffer),                            \
                              queueQUEUE_TYPE_BINARY_SEMAPHORE)
#define vSemaphoreCreateBinary(semaphore)                                      \
    do {                                                                       \
        (semaphore) = xSemaphoreCreateBinary();                                \
        if ((semaphore) != NULL) {                                             \
            (void)xSemaphoreGive(semaphore);                                   \
        }                                                                      \
    } while (0)
#define xSemaphoreCreateCounting(max, initial)                                 \
    xQueueCreateCountingSemaphore((max), (initial))
#define xSemaphoreCreateCountingStatic(max, initial, buffer)                   \
    xQueueCreateCountingSemaphoreStatic((max), (initial), (buffer))
#define xSemaphoreCreateMutex() xQueueCreateMutex(queueQUEUE_TYPE_MUTEX)
#define xSemaphoreCreateMutexStatic(buffer)                                    \
    xQueueCreateMutexStatic(queueQUEUE_TYPE_MUTEX, (buffer))
#define xSemaphoreCreateRecursiveMutex()                                       \
    xQueueCreateMutex(queueQUEUE_TYPE_RECURSIVE_MUTEX)
#define xSemaphoreCreateRecursiveMutexStatic(buffer)                           \
    xQueueCreateMutexStatic(queueQUEUE_TYPE_RECURSIVE_MUTEX, (buffer))

#define xSemaphoreTake(semaphore, ticks)                                       \
    xQueueSemaphoreTake((semaphore), (ticks))
#define xSemaphoreTakeRecursive(mutex, ticks)                                  \
    xQueueTakeMutexRecursive((mutex), (ticks))
#define xSemaphoreGive(semaphore)                                              \
    xQueueGenericSend((semaphore), NULL, semGIVE_BLOCK_TIME, queueSEND_TO_BACK)
#define xSemaphoreGiveRecursive(mutex) xQueueGiveMutexRecursive(mutex)
#define xSemaphoreGiveFromISR(semaphore, woken)                                \
    xQueueGiveFromISR((semaphore), (woken))
#define xSemaphoreTakeFromISR(semaphore, woken)                                \
    xQueueReceiveFromISR((semaphore), NULL, (woken))

#define xSemaphoreGetStaticBuffer(semaphore, buffer)                           \
    xQueueGenericGetStaticBuffers((semaphore), NULL, (buffer))

#define vSemaphoreDelete(semaphore) vQueueDelete(semaphore)
#define xSemaphoreGetMutexHolder(mutex) xQueueGetMutexHolder(mutex)
#define xSemaphoreGetMutexHolderFromISR(mutex)                                 \
    xQueueGetMutexHolderFromISR(mutex)
#define uxSemaphoreGetCount(semaphore) uxQueueMessagesWaiting(semaphore)
#define uxSemaphoreGetCountFromISR(semaphore)                                  \
    uxQueueMessagesWaitingFromISR(semaphore)

/*----- Typedefs -----------------------------------------------------*/

typedef QueueHandle_t SemaphoreHandle_t;

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
