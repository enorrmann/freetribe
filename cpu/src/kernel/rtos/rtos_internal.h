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
 * @file    rtos_internal.h
 *
 * @brief   Shared by the files of the scheduler. Not for programs.
 */

#ifndef RTOS_INTERNAL_H
#define RTOS_INTERNAL_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ft_arm.h"

#include "knl_sched.h"

#include "FreeRTOS.h"

#include "task.h"

/*----- Macros -------------------------------------------------------*/

#define CPSR_MODE_MASK 0x1f
#define CPSR_MODE_SYS 0x1f
#define CPSR_IRQ_MASKED 0x80

#define RTOS_STATIC_CHECK(type, private)                                       \
    _Static_assert(sizeof(type) >= sizeof(private),                            \
                   #type " is smaller than " #private)

/*----- Typedefs -----------------------------------------------------*/

/// Lists are circular. Its own first node marks the end.
typedef struct t_node {
    struct t_node *next;
    struct t_node *previous;
} t_node;

typedef t_node t_list;

struct QueueDefinition;

typedef struct tskTaskControlBlock {

    uint32_t *sp; ///< Used by assembly, must be the first.
    uint32_t *stack;

    t_node state; ///< In list of ready tasks, or of those with a time limit.
    t_node event; ///< In list of an object, highest priority first.
    t_node all;

    uint32_t wake; ///< Tick when time runs out.

    // One more than the priority seen by programs, 0 is for idle task.
    uint32_t level;
    uint32_t base;

    uint8_t status; ///< eReady, eBlocked, eSuspended or eDeleted.
    bool timed;     ///< Has a time limit.
    bool ordered;   ///< List of the object is by priority.
    bool aborted;   ///< Somebody else ended its wait.
    bool own_stack; ///< Memory was allocated by us.
    bool own_block;

    t_list *list; ///< Of the object it waits for, if any.

    /// Mutex it waits for, and the first of those it has.
    struct QueueDefinition *wanted;
    struct QueueDefinition *held;

    // Used by event groups.
    uint32_t bits;
    uint32_t options;

    uint64_t run_time;
    uint32_t number;
    TaskHookFunction_t tag;

    uint32_t notify_value[configTASK_NOTIFICATION_ARRAY_ENTRIES];
    uint8_t notify_state[configTASK_NOTIFICATION_ARRAY_ENTRIES];

    void *storage[configNUM_THREAD_LOCAL_STORAGE_POINTERS];
    char name[configMAX_TASK_NAME_LEN];

} t_task;

/*----- Extern variable declarations ---------------------------------*/

extern t_task *g_rtos_current;

/*----- Extern function prototypes -----------------------------------*/

// All of them must be called with interrupts masked, except the first.

/// End of a function that may have made another task ready. Restores the
/// interrupt mask, and switches if that task has more priority.
void rtos_exit(uint32_t state);

/// True if a switch will be made when interrupt ends.
bool rtos_switch_needed(void);

/// Stop current task, up to `ticks` if it is not portMAX_DELAY. Optionally
/// adds it to the list of an object, by priority or in order of arrival.
/// Returns when it is ready again, for whatever reason.
void rtos_wait(t_list *list, bool by_priority, TickType_t ticks);

/// Make ready the first task of a list, NULL if there are none.
t_task *rtos_wake_first(t_list *list);

/// It must be blocked.
void rtos_wake(t_task *task);

/// Result for functions which end in `FromISR`. Switch is made anyway.
void rtos_set_woken(const t_task *task, BaseType_t *woken);

/// First task of a list of an object.
t_task *rtos_first(const t_list *list);

/// Ticks left of `ticks` since `start`, 0 if it has passed.
TickType_t rtos_remaining(TickType_t start, TickType_t ticks);

/// Priority must be calculated again, mutexes or their waiters changed.
void rtos_update_priority(t_task *task);

/// Highest level of the tasks which wait for this mutex.
uint32_t rtos_queue_top_level(const struct QueueDefinition *queue);
struct QueueDefinition *rtos_queue_next_held(const struct QueueDefinition *q);
t_task *rtos_queue_holder(const struct QueueDefinition *queue);
void rtos_queue_release_all(t_task *task);

// For services of the kernel, in rtos_kernel.c.
void rtos_kernel_lock(t_knl_lock *lock);
bool rtos_kernel_try_lock(t_knl_lock *lock);
void rtos_kernel_unlock(t_knl_lock *lock);
void rtos_kernel_wait(t_knl_event *event, uint32_t ms);
void rtos_kernel_set(t_knl_event *event);
void rtos_kernel_service(void (*function)(void *));

/// Prepare lists. No effect after the first time.
void rtos_init(void);

/*----- Lists --------------------------------------------------------*/

static inline void list_init(t_list *list) {

    list->next = list;
    list->previous = list;
}

static inline bool list_empty(const t_list *list) { return list->next == list; }

static inline void list_insert_before(t_node *position, t_node *node) {

    t_node *previous = position->previous;

    node->next = position;
    node->previous = previous;
    previous->next = node;
    position->previous = node;
}

static inline void list_add_last(t_list *list, t_node *node) {

    list_insert_before(list, node);
}

static inline void list_remove(t_node *node) {

    node->next->previous = node->previous;
    node->previous->next = node->next;
}

#define TASK_OF(node, member)                                                  \
    ((t_task *)((uint8_t *)(node) - offsetof(t_task, member)))

/*----- Processor ----------------------------------------------------*/

/// True in interrupts, where it is not possible to wait.
static inline bool rtos_in_isr(void) {

    uint32_t cpsr;
    __asm volatile("mrs %0, cpsr" : "=r"(cpsr));

    return (cpsr & CPSR_MODE_MASK) != CPSR_MODE_SYS;
}

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
