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
 * @file    FreeRTOS.h
 *
 * @brief   Types and macros of the scheduler.
 *
 * Interface is that of FreeRTOS V11, so programs written for it work here. The
 * implementation is not theirs, it was written for this processor.
 *
 * Differences:
 *
 *  - Main loop of the kernel, with `app_run()`, is a task of priority 0. It
 *    never waits, so tasks of priority 0 share the time with it.
 *  - Scheduler starts when `app_init()` returns. `vTaskStartScheduler()` also
 *    starts it, and returns.
 *  - Functions for tasks can be called from interrupts if they do not wait.
 *  - There are no queue sets, co-routines nor memory protection.
 */

#ifndef INC_FREERTOS_H
#define INC_FREERTOS_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stddef.h>
#include <stdint.h>

#include "FreeRTOSConfig.h"

/*----- Macros -------------------------------------------------------*/

#define tskKERNEL_VERSION_NUMBER "V11 (Freetribe)"
#define tskKERNEL_VERSION_MAJOR 11
#define tskKERNEL_VERSION_MINOR 0
#define tskKERNEL_VERSION_BUILD 0

#define pdFALSE ((BaseType_t)0)
#define pdTRUE ((BaseType_t)1)
#define pdFALSE_UNSIGNED ((UBaseType_t)0)
#define pdTRUE_UNSIGNED ((UBaseType_t)1)
#define pdPASS (pdTRUE)
#define pdFAIL (pdFALSE)
#define errQUEUE_EMPTY ((BaseType_t)0)
#define errQUEUE_FULL ((BaseType_t)0)
#define errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY (-1)

#define pdMS_TO_TICKS(ms)                                                      \
    ((TickType_t)(((uint64_t)(ms) * configTICK_RATE_HZ) / 1000U))
#define pdTICKS_TO_MS(ticks)                                                   \
    ((TickType_t)(((uint64_t)(ticks) * 1000U) / configTICK_RATE_HZ))

#define portMAX_DELAY ((TickType_t)0xffffffffUL)
#define portTICK_PERIOD_MS ((TickType_t)(1000 / configTICK_RATE_HZ))
#define portTICK_RATE_MS portTICK_PERIOD_MS
#define portTICK_TYPE_IS_ATOMIC 1
#define portBYTE_ALIGNMENT 8
#define portSTACK_GROWTH (-1)
#define portNOP() __asm volatile("nop")
#define portMEMORY_BARRIER() __asm volatile("" ::: "memory")
#define portTASK_FUNCTION(function, parameters) void function(void *parameters)
#define portTASK_FUNCTION_PROTO(function, parameters)                          \
    void function(void *parameters)

#define portYIELD() vPortYield()
#define portYIELD_WITHIN_API() vPortYield()

/// Not needed, switch is made anyway when the interrupt ends.
#define portYIELD_FROM_ISR(woken) ((void)(woken))
#define portEND_SWITCHING_ISR(woken) portYIELD_FROM_ISR(woken)

#define portENTER_CRITICAL() vPortEnterCritical()
#define portEXIT_CRITICAL() vPortExitCritical()
#define portSET_INTERRUPT_MASK_FROM_ISR() ulPortSetInterruptMask()
#define portCLEAR_INTERRUPT_MASK_FROM_ISR(state) vPortClearInterruptMask(state)
#define portDISABLE_INTERRUPTS() ((void)ulPortSetInterruptMask())
#define portENABLE_INTERRUPTS() vPortEnableInterrupts()

/*----- Typedefs -----------------------------------------------------*/

typedef long BaseType_t;
typedef unsigned long UBaseType_t;
typedef uint32_t TickType_t;
typedef uint32_t StackType_t;

typedef void (*TaskFunction_t)(void *);
typedef void (*PendedFunction_t)(void *, uint32_t);

// Room for objects which the program allocates. Contents are private, sizes
// are checked where each one is implemented.
typedef struct {
    uint32_t reserved[36 + 2 * configTASK_NOTIFICATION_ARRAY_ENTRIES +
                      configNUM_THREAD_LOCAL_STORAGE_POINTERS +
                      (configMAX_TASK_NAME_LEN + 3) / 4];
} StaticTask_t;

typedef struct {
    uint32_t reserved[24];
} StaticQueue_t;

typedef StaticQueue_t StaticSemaphore_t;

typedef struct {
    uint32_t reserved[14];
} StaticTimer_t;

typedef struct {
    uint32_t reserved[8];
} StaticEventGroup_t;

typedef struct {
    uint32_t reserved[14];
} StaticStreamBuffer_t;

typedef StaticStreamBuffer_t StaticMessageBuffer_t;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

void vPortYield(void);
void vPortEnterCritical(void);
void vPortExitCritical(void);
uint32_t ulPortSetInterruptMask(void);
void vPortClearInterruptMask(uint32_t state);
void vPortEnableInterrupts(void);

void *pvPortMalloc(size_t size);
void *pvPortCalloc(size_t count, size_t size);
void vPortFree(void *p);
size_t xPortGetFreeHeapSize(void);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
