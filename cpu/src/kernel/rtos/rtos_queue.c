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
 * @file    rtos_queue.c
 *
 * @brief   Queues, semaphores and mutexes.
 *
 * As in FreeRTOS, a task which was waiting is made ready and tries again. One
 * with more priority can get the item first.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rtos_internal.h"

#include "queue.h"
#include "semphr.h"

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

typedef struct QueueDefinition {

    uint8_t *storage;
    uint32_t length;
    uint32_t item_size; ///< 0 for semaphores, only `count` is used.
    uint32_t count;
    uint32_t read;
    uint32_t write;

    t_list receivers;
    t_list senders;

    // For mutexes.
    t_task *holder;
    struct QueueDefinition *next_held;
    uint32_t recursion;

    uint8_t type;
    bool own_memory;

} t_queue;

RTOS_STATIC_CHECK(StaticQueue_t, t_queue);

/*----- Static variable definitions ----------------------------------*/

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static void _init(t_queue *queue, uint32_t length, uint32_t item_size,
                  uint8_t *storage, uint8_t type);
static bool _is_mutex(const t_queue *queue);
static void _copy(void *dest, const void *src, uint32_t size);
static void _put(t_queue *queue, const void *item, BaseType_t position);
static void _get(t_queue *queue, void *item, bool remove);
static void _mutex_taken(t_queue *queue);
static void _mutex_given(t_queue *queue);
static BaseType_t _receive(t_queue *queue, void *item, TickType_t ticks,
                           bool remove);

/*----- Used by other files of the scheduler -------------------------*/

uint32_t rtos_queue_top_level(const t_queue *queue) {

    const t_task *first = rtos_first(&queue->receivers);

    return first != NULL ? first->level : 0;
}

struct QueueDefinition *rtos_queue_next_held(const t_queue *queue) {

    return queue->next_held;
}

t_task *rtos_queue_holder(const t_queue *queue) { return queue->holder; }

void rtos_queue_release_all(t_task *task) {

    for (t_queue *q = task->held; q != NULL; q = q->next_held) {
        q->holder = NULL;
    }
    task->held = NULL;
}

/*----- Extern function implementations ------------------------------*/

QueueHandle_t xQueueGenericCreate(UBaseType_t length, UBaseType_t item_size,
                                  uint8_t type) {

    configASSERT(length);

    uint64_t size = (uint64_t)length * item_size + sizeof(t_queue);
    t_queue *queue = size < INT32_MAX ? pvPortMalloc(size) : NULL;

    if (queue != NULL) {
        _init(queue, length, item_size, (uint8_t *)(queue + 1), type);
        queue->own_memory = true;
    }

    return queue;
}

QueueHandle_t xQueueGenericCreateStatic(UBaseType_t length,
                                        UBaseType_t item_size, uint8_t *storage,
                                        StaticQueue_t *buffer, uint8_t type) {

    configASSERT(length && buffer != NULL && (storage != NULL || !item_size));

    t_queue *queue = (t_queue *)buffer;

    _init(queue, length, item_size, storage, type);

    return queue;
}

BaseType_t xQueueGenericGetStaticBuffers(QueueHandle_t queue, uint8_t **storage,
                                         StaticQueue_t **buffer) {

    if (queue->own_memory) {
        return pdFALSE;
    }

    if (storage != NULL) {
        *storage = queue->storage;
    }
    *buffer = (StaticQueue_t *)queue;

    return pdTRUE;
}

void vQueueDelete(QueueHandle_t queue) {

    if (queue->own_memory) {
        vPortFree(queue);
    }
}

BaseType_t xQueueGenericReset(QueueHandle_t queue, BaseType_t is_new) {

    uint32_t state = arm_irq_save();

    queue->count = 0;
    queue->read = 0;
    queue->write = 0;

    // Those waiting to receive have nothing new.
    rtos_wake_first(&queue->senders);

    rtos_exit(state);

    return pdPASS;
}

BaseType_t xQueueGenericSend(QueueHandle_t queue, const void *item,
                             TickType_t ticks, BaseType_t position) {

    TickType_t start = xTaskGetTickCount();
    TickType_t remaining = ticks;

    while (true) {

        uint32_t state = arm_irq_save();

        if (queue->count < queue->length || position == queueOVERWRITE) {

            if (_is_mutex(queue)) {
                _mutex_given(queue);
            }

            _put(queue, item, position);
            rtos_wake_first(&queue->receivers);
            rtos_exit(state);

            return pdPASS;
        }

        if (remaining == 0) {
            arm_irq_restore(state);
            return errQUEUE_FULL;
        }

        rtos_wait(&queue->senders, true, remaining);
        remaining = rtos_remaining(start, ticks);

        arm_irq_restore(state);
    }
}

BaseType_t xQueueGenericSendFromISR(QueueHandle_t queue, const void *item,
                                    BaseType_t *woken, BaseType_t position) {

    BaseType_t result = errQUEUE_FULL;
    uint32_t state = arm_irq_save();

    if (queue->count < queue->length || position == queueOVERWRITE) {

        // They belong to tasks.
        configASSERT(!_is_mutex(queue));

        _put(queue, item, position);

        rtos_set_woken(rtos_wake_first(&queue->receivers), woken);
        result = pdPASS;
    }

    rtos_exit(state);

    return result;
}

BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t ticks) {

    return _receive(queue, item, ticks, true);
}

BaseType_t xQueuePeek(QueueHandle_t queue, void *item, TickType_t ticks) {

    return _receive(queue, item, ticks, false);
}

BaseType_t xQueueReceiveFromISR(QueueHandle_t queue, void *item,
                                BaseType_t *woken) {

    BaseType_t result = pdFAIL;
    uint32_t state = arm_irq_save();

    if (queue->count) {

        _get(queue, item, true);

        rtos_set_woken(rtos_wake_first(&queue->senders), woken);
        result = pdPASS;
    }

    rtos_exit(state);

    return result;
}

BaseType_t xQueuePeekFromISR(QueueHandle_t queue, void *item) {

    return _receive(queue, item, 0, false);
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t queue) {

    return ((volatile t_queue *)queue)->count;
}

UBaseType_t uxQueueMessagesWaitingFromISR(QueueHandle_t queue) {

    return uxQueueMessagesWaiting(queue);
}

UBaseType_t uxQueueSpacesAvailable(QueueHandle_t queue) {

    return queue->length - uxQueueMessagesWaiting(queue);
}

BaseType_t xQueueIsQueueEmptyFromISR(QueueHandle_t queue) {

    return uxQueueMessagesWaiting(queue) == 0 ? pdTRUE : pdFALSE;
}

BaseType_t xQueueIsQueueFullFromISR(QueueHandle_t queue) {

    return uxQueueMessagesWaiting(queue) == queue->length ? pdTRUE : pdFALSE;
}

UBaseType_t uxQueueGetQueueItemSize(QueueHandle_t queue) {

    return queue->item_size;
}

UBaseType_t uxQueueGetQueueLength(QueueHandle_t queue) { return queue->length; }

/*----- Semaphores ---------------------------------------------------*/

QueueHandle_t xQueueCreateMutex(uint8_t type) {

    t_queue *queue = xQueueGenericCreate(1, 0, type);

    if (queue != NULL) {
        queue->count = 1;
    }

    return queue;
}

QueueHandle_t xQueueCreateMutexStatic(uint8_t type, StaticQueue_t *buffer) {

    t_queue *queue = xQueueGenericCreateStatic(1, 0, NULL, buffer, type);

    queue->count = 1;

    return queue;
}

QueueHandle_t xQueueCreateCountingSemaphore(UBaseType_t max,
                                            UBaseType_t initial) {

    configASSERT(initial <= max);

    t_queue *queue =
        xQueueGenericCreate(max, 0, queueQUEUE_TYPE_COUNTING_SEMAPHORE);

    if (queue != NULL) {
        queue->count = initial;
    }

    return queue;
}

QueueHandle_t xQueueCreateCountingSemaphoreStatic(UBaseType_t max,
                                                  UBaseType_t initial,
                                                  StaticQueue_t *buffer) {

    configASSERT(initial <= max);

    t_queue *queue = xQueueGenericCreateStatic(
        max, 0, NULL, buffer, queueQUEUE_TYPE_COUNTING_SEMAPHORE);

    queue->count = initial;

    return queue;
}

BaseType_t xQueueSemaphoreTake(QueueHandle_t queue, TickType_t ticks) {

    TickType_t start = xTaskGetTickCount();
    TickType_t remaining = ticks;

    configASSERT(queue->item_size == 0);

    while (true) {

        uint32_t state = arm_irq_save();

        if (queue->count) {

            queue->count--;

            if (_is_mutex(queue)) {
                _mutex_taken(queue);
            }

            rtos_wake_first(&queue->senders);
            rtos_exit(state);

            return pdPASS;
        }

        if (remaining == 0) {
            arm_irq_restore(state);
            return errQUEUE_EMPTY;
        }

        if (_is_mutex(queue) && g_rtos_current != NULL) {
            // Who has it gets our priority while we wait.
            g_rtos_current->wanted = queue;
        }

        rtos_wait(&queue->receivers, true, remaining);
        remaining = rtos_remaining(start, ticks);

        arm_irq_restore(state);
    }
}

BaseType_t xQueueGiveFromISR(QueueHandle_t queue, BaseType_t *woken) {

    return xQueueGenericSendFromISR(queue, NULL, woken, queueSEND_TO_BACK);
}

BaseType_t xQueueTakeMutexRecursive(QueueHandle_t queue, TickType_t ticks) {

    if (queue->holder != NULL && queue->holder == g_rtos_current) {
        queue->recursion++;
        return pdPASS;
    }

    BaseType_t result = xQueueSemaphoreTake(queue, ticks);

    if (result == pdPASS) {
        queue->recursion = 1;
    }

    return result;
}

BaseType_t xQueueGiveMutexRecursive(QueueHandle_t queue) {

    if (queue->holder == NULL || queue->holder != g_rtos_current) {
        return pdFAIL;
    }

    if (--queue->recursion == 0) {
        xQueueGenericSend(queue, NULL, 0, queueSEND_TO_BACK);
    }

    return pdPASS;
}

TaskHandle_t xQueueGetMutexHolder(QueueHandle_t queue) {

    return _is_mutex(queue) ? queue->holder : NULL;
}

TaskHandle_t xQueueGetMutexHolderFromISR(QueueHandle_t queue) {

    return xQueueGetMutexHolder(queue);
}

/*----- Static function implementations ------------------------------*/

static void _init(t_queue *queue, uint32_t length, uint32_t item_size,
                  uint8_t *storage, uint8_t type) {

    memset(queue, 0, sizeof(*queue));

    queue->storage = storage;
    queue->length = length;
    queue->item_size = item_size;
    queue->type = type;

    list_init(&queue->receivers);
    list_init(&queue->senders);
}

static bool _is_mutex(const t_queue *queue) {

    return queue->type == queueQUEUE_TYPE_MUTEX ||
           queue->type == queueQUEUE_TYPE_RECURSIVE_MUTEX;
}

/// Most items are a word, a pointer for example.
static void _copy(void *dest, const void *src, uint32_t size) {

    if (size == 4 && (((uintptr_t)dest | (uintptr_t)src) & 3) == 0) {

        typedef uint32_t __attribute__((may_alias)) t_word;

        *(t_word *)dest = *(const t_word *)src;

    } else if (size) {
        memcpy(dest, src, size);
    }
}

static void _put(t_queue *queue, const void *item, BaseType_t position) {

    uint32_t last = queue->length - 1;

    if (queue->item_size == 0) {
        if (queue->count < queue->length) {
            queue->count++;
        }
        return;
    }

    if (position == queueOVERWRITE && queue->count) {

        // Replace the last one that was sent.
        queue->write = queue->write ? queue->write - 1 : last;
        queue->count--;
    }

    uint32_t index = queue->write;

    if (position == queueSEND_TO_FRONT) {
        queue->read = queue->read ? queue->read - 1 : last;
        index = queue->read;
    } else {
        queue->write = index == last ? 0 : index + 1;
    }

    _copy(queue->storage + index * queue->item_size, item, queue->item_size);

    queue->count++;
}

static void _get(t_queue *queue, void *item, bool remove) {

    if (queue->item_size) {

        _copy(item, queue->storage + queue->read * queue->item_size,
              queue->item_size);

        if (remove) {
            queue->read =
                queue->read == queue->length - 1 ? 0 : queue->read + 1;
        }
    }

    if (remove) {
        queue->count--;
    }
}

static BaseType_t _receive(t_queue *queue, void *item, TickType_t ticks,
                           bool remove) {

    TickType_t start = xTaskGetTickCount();
    TickType_t remaining = ticks;

    while (true) {

        uint32_t state = arm_irq_save();

        if (queue->count) {

            _get(queue, item, remove);

            // If it is still there, somebody else may want it.
            rtos_wake_first(remove ? &queue->senders : &queue->receivers);
            rtos_exit(state);

            return pdPASS;
        }

        if (remaining == 0) {
            arm_irq_restore(state);
            return errQUEUE_EMPTY;
        }

        rtos_wait(&queue->receivers, true, remaining);
        remaining = rtos_remaining(start, ticks);

        arm_irq_restore(state);
    }
}

static void _mutex_taken(t_queue *queue) {

    // NULL before the scheduler starts, nobody else can want it then.
    t_task *task = g_rtos_current;

    queue->holder = task;

    if (task != NULL) {
        queue->next_held = task->held;
        task->held = queue;

        // Others can still be waiting, if we were faster.
        if (!list_empty(&queue->receivers)) {
            rtos_update_priority(task);
        }
    }
}

static void _mutex_given(t_queue *queue) {

    t_task *task = queue->holder;

    if (task == NULL) {
        return;
    }

    configASSERT(task == g_rtos_current);

    struct QueueDefinition **p = &task->held;

    while (*p != queue) {
        p = &(*p)->next_held;
    }
    *p = queue->next_held;

    queue->next_held = NULL;
    queue->holder = NULL;

    // Back to its own priority, or that of those who wait for another one.
    if (task->level != task->base) {
        rtos_update_priority(task);
    }
}

/*----- End of file --------------------------------------------------*/
