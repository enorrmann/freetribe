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
 * @file    FreeRTOSConfig.h
 *
 * @brief   Options of the scheduler.
 *
 * Kernel and app are built together. An app can change any of these with a
 * file named `app_rtos_config.h` in its folder.
 */

#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

/*----- Includes -----------------------------------------------------*/

#if __has_include("app_rtos_config.h")
#include "app_rtos_config.h"
#endif

/*----- Macros -------------------------------------------------------*/

// Each priority is a bit of a word. One is reserved for the idle task.
#ifndef configMAX_PRIORITIES
#define configMAX_PRIORITIES 31
#endif

// In words of 32 bits.
#ifndef configMINIMAL_STACK_SIZE
#define configMINIMAL_STACK_SIZE 256
#endif

#ifndef configMAX_TASK_NAME_LEN
#define configMAX_TASK_NAME_LEN 16
#endif

#ifndef configTASK_NOTIFICATION_ARRAY_ENTRIES
#define configTASK_NOTIFICATION_ARRAY_ENTRIES 2
#endif

#ifndef configNUM_THREAD_LOCAL_STORAGE_POINTERS
#define configNUM_THREAD_LOCAL_STORAGE_POINTERS 2
#endif

#ifndef configTIMER_TASK_PRIORITY
#define configTIMER_TASK_PRIORITY (configMAX_PRIORITIES - 1)
#endif

#ifndef configTIMER_QUEUE_LENGTH
#define configTIMER_QUEUE_LENGTH 16
#endif

#ifndef configTIMER_TASK_STACK_DEPTH
#define configTIMER_TASK_STACK_DEPTH 1024
#endif

// Task of the kernel which moves audio to files and takes care of the card. It
// has little to do, but must do it each 5 ms. Tasks that calculate audio for
// the next millisecond should have more priority, and the rest less.
#ifndef configSERVICE_TASK_PRIORITY
#define configSERVICE_TASK_PRIORITY (configMAX_PRIORITIES / 2)
#endif

#ifndef configSERVICE_TASK_STACK_DEPTH
#define configSERVICE_TASK_STACK_DEPTH 1024
#endif

// Time used by each task, two reads of a timer in each switch.
#ifndef configGENERATE_RUN_TIME_STATS
#define configGENERATE_RUN_TIME_STATS 1
#endif

#ifndef configASSERT
void vAssertCalled(const char *file, unsigned long line);
#define configASSERT(x)                                                        \
    do {                                                                       \
        if (!(x)) {                                                            \
            vAssertCalled(__FILE__, __LINE__);                                 \
        }                                                                      \
    } while (0)
#endif

// Fixed. Defined because programs written for FreeRTOS may check them.
#define configTICK_RATE_HZ 1000
#define configCPU_CLOCK_HZ 300000000
#define configUSE_PREEMPTION 1
#define configUSE_TIME_SLICING 1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 1
#define configUSE_MUTEXES 1
#define configUSE_RECURSIVE_MUTEXES 1
#define configUSE_COUNTING_SEMAPHORES 1
#define configUSE_TASK_NOTIFICATIONS 1
#define configUSE_TIMERS 1
#define configUSE_EVENT_GROUPS 1
#define configUSE_STREAM_BUFFERS 1
#define configUSE_QUEUE_SETS 0
#define configUSE_CO_ROUTINES 0
#define configUSE_TRACE_FACILITY 1
#define configSUPPORT_DYNAMIC_ALLOCATION 1
#define configSUPPORT_STATIC_ALLOCATION 1
#define configCHECK_FOR_STACK_OVERFLOW 1
#define configQUEUE_REGISTRY_SIZE 0
#define configNUMBER_OF_CORES 1
#define configSTACK_DEPTH_TYPE uint32_t
#define configRUN_TIME_COUNTER_TYPE uint64_t

#endif

/*----- End of file --------------------------------------------------*/
