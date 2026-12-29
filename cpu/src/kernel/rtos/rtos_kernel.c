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
 * @file    rtos_kernel.c
 *
 * @brief   What services of the kernel use, see `knl_sched.h`.
 */

/*----- Includes -----------------------------------------------------*/

#include <stddef.h>
#include <stdint.h>

#include "knl_sched.h"

#include "rtos_internal.h"

#include "semphr.h"

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

typedef char t_lock_check[sizeof(((t_knl_lock *)0)->memory) >=
                                  sizeof(StaticSemaphore_t)
                              ? 1
                              : -1];

/*----- Static variable definitions ----------------------------------*/

static StaticTask_t g_service;
static StackType_t g_service_stack[configSERVICE_TASK_STACK_DEPTH]
    __attribute__((aligned(8)));

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static bool _can_wait(void);
static bool _take(t_knl_lock *lock, TickType_t ticks);

/*----- Extern function implementations ------------------------------*/

void rtos_kernel_lock(t_knl_lock *lock) { _take(lock, portMAX_DELAY); }

bool rtos_kernel_try_lock(t_knl_lock *lock) { return _take(lock, 0); }

void rtos_kernel_unlock(t_knl_lock *lock) {

    // No effect if it was taken before the scheduler started.
    if (lock->handle != NULL && !rtos_in_isr()) {
        xSemaphoreGiveRecursive((SemaphoreHandle_t)lock->handle);
    }
}

void rtos_kernel_wait(t_knl_event *event, uint32_t ms) {

    if (!_can_wait()) {
        return;
    }

    uint32_t state = arm_irq_save();

    if (event == NULL) {
        rtos_wait(NULL, false, ms);

    } else {

        if (!event->set) {
            event->task = g_rtos_current;
            rtos_wait(NULL, false, ms);
            event->task = NULL;
        }
        event->set = false;
    }

    arm_irq_restore(state);
}

void rtos_kernel_set(t_knl_event *event) {

    uint32_t state = arm_irq_save();
    t_task *task = event->task;

    event->set = true;

    if (task != NULL && task->status == eBlocked) {
        rtos_wake(task);
    }

    rtos_exit(state);
}

void rtos_kernel_service(void (*function)(void *)) {

    xTaskCreateStatic(function, "services", configSERVICE_TASK_STACK_DEPTH,
                      NULL, configSERVICE_TASK_PRIORITY, g_service_stack,
                      &g_service);
}

/*----- Static function implementations ------------------------------*/

static bool _can_wait(void) {

    return xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && !rtos_in_isr();
}

static bool _take(t_knl_lock *lock, TickType_t ticks) {

    if (!_can_wait()) {
        return true; // Nobody else can run.
    }

    if (lock->handle == NULL) {

        taskENTER_CRITICAL();

        // Another task may have done it just now.
        if (lock->handle == NULL) {
            lock->handle = xSemaphoreCreateRecursiveMutexStatic(
                (StaticSemaphore_t *)lock->memory);
        }

        taskEXIT_CRITICAL();
    }

    return xSemaphoreTakeRecursive((SemaphoreHandle_t)lock->handle, ticks);
}

/*----- End of file --------------------------------------------------*/
