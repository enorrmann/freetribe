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
 * @file    rtos_event.c
 *
 * @brief   Groups of events.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rtos_internal.h"

#include "event_groups.h"

/*----- Macros -------------------------------------------------------*/

#define RESERVED_BITS 0xff000000

// Options of a task which waits.
#define OPTION_CLEAR (1 << 0)
#define OPTION_ALL (1 << 1)
#define OPTION_DONE (1 << 2)

/*----- Typedefs -----------------------------------------------------*/

typedef struct EventGroupDef_t {
    EventBits_t bits;
    t_list waiting; ///< In order of arrival.
    bool own_memory;
} t_event_group;

RTOS_STATIC_CHECK(StaticEventGroup_t, t_event_group);

/*----- Static variable definitions ----------------------------------*/

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static bool _met(EventBits_t bits, EventBits_t wanted, bool all);
static void _set(t_event_group *group, EventBits_t bits);
static EventBits_t _wait(t_event_group *group, EventBits_t bits,
                         uint32_t options, TickType_t ticks);

/*----- Extern function implementations ------------------------------*/

EventGroupHandle_t xEventGroupCreate(void) {

    t_event_group *group = pvPortMalloc(sizeof(*group));

    if (group != NULL) {
        xEventGroupCreateStatic((StaticEventGroup_t *)group);
        group->own_memory = true;
    }

    return group;
}

EventGroupHandle_t xEventGroupCreateStatic(StaticEventGroup_t *buffer) {

    t_event_group *group = (t_event_group *)buffer;

    group->bits = 0;
    group->own_memory = false;
    list_init(&group->waiting);

    return group;
}

BaseType_t xEventGroupGetStaticBuffer(EventGroupHandle_t group,
                                      StaticEventGroup_t **buffer) {

    if (group->own_memory) {
        return pdFALSE;
    }

    *buffer = (StaticEventGroup_t *)group;

    return pdTRUE;
}

/// Those waiting return with no events.
void vEventGroupDelete(EventGroupHandle_t group) {

    uint32_t state = arm_irq_save();
    t_task *task;

    while ((task = rtos_first(&group->waiting)) != NULL) {
        task->bits = 0;
        task->options |= OPTION_DONE;
        rtos_wake(task);
    }

    rtos_exit(state);

    if (group->own_memory) {
        vPortFree(group);
    }
}

EventBits_t xEventGroupWaitBits(EventGroupHandle_t group, EventBits_t bits,
                                BaseType_t clear_on_exit, BaseType_t wait_all,
                                TickType_t ticks) {

    configASSERT(bits && !(bits & RESERVED_BITS));

    uint32_t options =
        (clear_on_exit ? OPTION_CLEAR : 0) | (wait_all ? OPTION_ALL : 0);

    uint32_t state = arm_irq_save();
    EventBits_t result = group->bits;

    if (_met(result, bits, wait_all)) {
        if (clear_on_exit) {
            group->bits &= ~bits;
        }
    } else if (ticks) {
        result = _wait(group, bits, options, ticks);
    }

    arm_irq_restore(state);

    return result;
}

EventBits_t xEventGroupSetBits(EventGroupHandle_t group, EventBits_t bits) {

    configASSERT(!(bits & RESERVED_BITS));

    uint32_t state = arm_irq_save();

    _set(group, bits);

    EventBits_t result = group->bits;

    rtos_exit(state);

    return result;
}

BaseType_t xEventGroupSetBitsFromISR(EventGroupHandle_t group,
                                     EventBits_t bits, BaseType_t *woken) {

    uint32_t state = arm_irq_save();

    _set(group, bits);

    if (woken != NULL && rtos_switch_needed()) {
        *woken = pdTRUE;
    }

    rtos_exit(state);

    return pdPASS;
}

/// Returns events as they were before.
EventBits_t xEventGroupClearBits(EventGroupHandle_t group, EventBits_t bits) {

    uint32_t state = arm_irq_save();

    EventBits_t result = group->bits;
    group->bits = result & ~bits;

    arm_irq_restore(state);

    return result;
}

EventBits_t xEventGroupSync(EventGroupHandle_t group, EventBits_t set,
                            EventBits_t wait, TickType_t ticks) {

    configASSERT(wait && !((set | wait) & RESERVED_BITS));

    uint32_t state = arm_irq_save();

    EventBits_t result = group->bits | set;

    _set(group, set);

    if ((result & wait) == wait) {
        // We are the last one.
        group->bits &= ~wait;

    } else if (ticks) {
        result = _wait(group, wait, OPTION_CLEAR | OPTION_ALL, ticks);

    } else {
        result = group->bits;
    }

    rtos_exit(state);

    return result;
}

/*----- Static function implementations ------------------------------*/

static bool _met(EventBits_t bits, EventBits_t wanted, bool all) {

    return all ? (bits & wanted) == wanted : (bits & wanted) != 0;
}

/// Tell all the tasks which waited for this. Their events are only cleared
/// after all of them have seen them.
static void _set(t_event_group *group, EventBits_t bits) {

    EventBits_t clear = 0;

    group->bits |= bits;

    t_node *node = group->waiting.next;

    while (node != &group->waiting) {

        t_task *task = TASK_OF(node, event);
        node = node->next;

        if (_met(group->bits, task->bits, task->options & OPTION_ALL)) {

            if (task->options & OPTION_CLEAR) {
                clear |= task->bits;
            }

            task->bits = group->bits;
            task->options |= OPTION_DONE;
            rtos_wake(task);
        }
    }

    group->bits &= ~clear;
}

static EventBits_t _wait(t_event_group *group, EventBits_t bits,
                         uint32_t options, TickType_t ticks) {

    t_task *task = g_rtos_current;

    task->bits = bits;
    task->options = options;

    rtos_wait(&group->waiting, false, ticks);

    if (task->options & OPTION_DONE) {
        return task->bits;
    }

    // Out of time. They can have arrived just before we could run.
    EventBits_t result = group->bits;

    if (options & OPTION_CLEAR && _met(result, bits, options & OPTION_ALL)) {
        group->bits &= ~bits;
    }

    return result;
}

/*----- End of file --------------------------------------------------*/
