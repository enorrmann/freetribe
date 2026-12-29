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
 * @file    rtos_timer.c
 *
 * @brief   Software timers. A task calls their functions, so they can take as
 *          long as they need, but must not wait.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rtos_internal.h"

#include "queue.h"
#include "timers.h"

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

typedef struct tmrTimerControl {
    t_node node; ///< In list of active timers, first to end first.
    const char *name;
    TickType_t period;
    TickType_t expiry;
    void *id;
    TimerCallbackFunction_t callback;
    bool reload;
    bool active;
    bool own_memory;
} t_timer;

RTOS_STATIC_CHECK(StaticTimer_t, t_timer);

typedef struct {
    BaseType_t command;
    union {
        t_timer *timer;
        void *parameter;
    };
    TickType_t value;
    PendedFunction_t function;
} t_command;

/*----- Static variable definitions ----------------------------------*/

// Only used by the task.
static t_list g_active;

static QueueHandle_t g_queue = NULL;
static TaskHandle_t g_task;

static StaticQueue_t g_queue_buffer;
static t_command g_queue_storage[configTIMER_QUEUE_LENGTH];
static StaticTask_t g_task_buffer;
static StackType_t g_stack[configTIMER_TASK_STACK_DEPTH]
    __attribute__((aligned(8)));

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static void _start(void);
static void _timer_task(void *parameters);
static void _process(const t_command *command);
static void _insert(t_timer *timer);
static void _remove(t_timer *timer);
static BaseType_t _send(const t_command *command, TickType_t ticks);

/*----- Extern function implementations ------------------------------*/

TimerHandle_t xTimerCreate(const char *name, TickType_t period,
                           BaseType_t reload, void *id,
                           TimerCallbackFunction_t callback) {

    t_timer *timer = pvPortMalloc(sizeof(*timer));

    if (timer != NULL) {
        xTimerCreateStatic(name, period, reload, id, callback,
                           (StaticTimer_t *)timer);
        timer->own_memory = true;
    }

    return timer;
}

TimerHandle_t xTimerCreateStatic(const char *name, TickType_t period,
                                 BaseType_t reload, void *id,
                                 TimerCallbackFunction_t callback,
                                 StaticTimer_t *buffer) {

    t_timer *timer = (t_timer *)buffer;

    configASSERT(period);

    _start();

    memset(timer, 0, sizeof(*timer));

    timer->name = name;
    timer->period = period;
    timer->reload = reload != pdFALSE;
    timer->id = id;
    timer->callback = callback;

    return timer;
}

BaseType_t xTimerGetStaticBuffer(TimerHandle_t timer, StaticTimer_t **buffer) {

    if (timer->own_memory) {
        return pdFALSE;
    }

    *buffer = (StaticTimer_t *)timer;

    return pdTRUE;
}

BaseType_t xTimerGenericCommandFromTask(TimerHandle_t timer,
                                        BaseType_t command, TickType_t value,
                                        BaseType_t *woken, TickType_t ticks) {

    t_command message = {.command = command, .timer = timer, .value = value};

    return _send(&message, ticks);
}

BaseType_t xTimerGenericCommandFromISR(TimerHandle_t timer, BaseType_t command,
                                       TickType_t value, BaseType_t *woken,
                                       TickType_t ticks) {

    t_command message = {.command = command, .timer = timer, .value = value};

    return xQueueSendFromISR(g_queue, &message, woken);
}

BaseType_t xTimerPendFunctionCall(PendedFunction_t function, void *parameter,
                                  uint32_t value, TickType_t ticks) {

    t_command message = {
        .command = tmrCOMMAND_EXECUTE_CALLBACK,
        .function = function,
        .parameter = parameter,
        .value = value,
    };

    _start();

    return _send(&message, ticks);
}

BaseType_t xTimerPendFunctionCallFromISR(PendedFunction_t function,
                                         void *parameter, uint32_t value,
                                         BaseType_t *woken) {

    t_command message = {
        .command = tmrCOMMAND_EXECUTE_CALLBACK,
        .function = function,
        .parameter = parameter,
        .value = value,
    };

    // Its task must have been created before, by any other function.
    configASSERT(g_queue != NULL);

    return xQueueSendFromISR(g_queue, &message, woken);
}

BaseType_t xTimerIsTimerActive(TimerHandle_t timer) {

    return ((volatile t_timer *)timer)->active ? pdTRUE : pdFALSE;
}

void *pvTimerGetTimerID(TimerHandle_t timer) { return timer->id; }

void vTimerSetTimerID(TimerHandle_t timer, void *id) { timer->id = id; }

const char *pcTimerGetName(TimerHandle_t timer) { return timer->name; }

void vTimerSetReloadMode(TimerHandle_t timer, BaseType_t reload) {

    timer->reload = reload != pdFALSE;
}

BaseType_t xTimerGetReloadMode(TimerHandle_t timer) {

    return timer->reload ? pdTRUE : pdFALSE;
}

UBaseType_t uxTimerGetReloadMode(TimerHandle_t timer) { return timer->reload; }

TickType_t xTimerGetPeriod(TimerHandle_t timer) { return timer->period; }

TickType_t xTimerGetExpiryTime(TimerHandle_t timer) { return timer->expiry; }

TaskHandle_t xTimerGetTimerDaemonTaskHandle(void) { return g_task; }

/*----- Static function implementations ------------------------------*/

/// Create the task the first time that somebody needs it.
static void _start(void) {

    if (g_queue != NULL) {
        return;
    }

    // Another task may be doing the same.
    vPortEnterCritical();

    if (g_queue != NULL) {
        vPortExitCritical();
        return;
    }

    list_init(&g_active);

    g_queue = xQueueCreateStatic(configTIMER_QUEUE_LENGTH, sizeof(t_command),
                                 (uint8_t *)g_queue_storage, &g_queue_buffer);

    g_task = xTaskCreateStatic(_timer_task, "Tmr Svc",
                               configTIMER_TASK_STACK_DEPTH, NULL,
                               configTIMER_TASK_PRIORITY, g_stack,
                               &g_task_buffer);

    vPortExitCritical();
}

static BaseType_t _send(const t_command *command, TickType_t ticks) {

    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        ticks = 0; // It is not possible to wait.
    }

    return xQueueSendToBack(g_queue, command, ticks);
}

static void _timer_task(void *parameters) {

    t_command command;

    while (true) {

        TickType_t wait = portMAX_DELAY;

        if (!list_empty(&g_active)) {

            t_timer *timer = (t_timer *)g_active.next;
            int32_t rest = timer->expiry - xTaskGetTickCount();

            if (rest <= 0) {

                _remove(timer);

                if (timer->reload) {
                    // From when it should have been. If we are late, those
                    // which were missed are called too.
                    timer->expiry += timer->period;
                    _insert(timer);
                }

                timer->callback(timer);
                continue;
            }

            wait = rest;
        }

        if (xQueueReceive(g_queue, &command, wait) == pdPASS) {
            _process(&command);
        }
    }
}

static void _process(const t_command *command) {

    t_timer *timer = command->timer;

    if (command->command == tmrCOMMAND_EXECUTE_CALLBACK) {
        command->function(command->parameter, command->value);
        return;
    }

    _remove(timer);

    switch (command->command) {

    case tmrCOMMAND_START:
    case tmrCOMMAND_RESET:
        // Since the command was sent, not since we received it.
        timer->expiry = command->value + timer->period;
        _insert(timer);
        break;

    case tmrCOMMAND_CHANGE_PERIOD:
        timer->period = command->value;
        timer->expiry = xTaskGetTickCount() + timer->period;
        _insert(timer);
        break;

    case tmrCOMMAND_DELETE:
        if (timer->own_memory) {
            vPortFree(timer);
        }
        break;

    default:
        break;
    }
}

static void _insert(t_timer *timer) {

    t_node *position = g_active.next;

    while (position != &g_active &&
           (int32_t)(((t_timer *)position)->expiry - timer->expiry) <= 0) {
        position = position->next;
    }

    list_insert_before(position, &timer->node);
    timer->active = true;
}

static void _remove(t_timer *timer) {

    if (timer->active) {
        list_remove(&timer->node);
        timer->active = false;
    }
}

/*----- End of file --------------------------------------------------*/
