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
 * @file    rtos_task.c
 *
 * @brief   Tasks, time and notifications.
 *
 * Each priority has a list of tasks ready to run, and a bit in a word which
 * tells if there are any. Next task is found with a single CLZ, so the cost
 * does not depend on how many there are.
 *
 * Task which is running is always the first of its list.
 */

/*----- Includes -----------------------------------------------------*/

#include <malloc.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "svc_delay.h"

#include "rtos_internal.h"

/*----- Macros -------------------------------------------------------*/

#define LEVELS (configMAX_PRIORITIES + 1)
#define LEVEL_IDLE 0
#define LEVEL_MAIN 1

// Same value as init.S, for the main stack.
#define STACK_FILL 0xdeadc0de

// Registers of a task that was interrupted, see rtos_port.S.
#define FRAME_WORDS 17
#define FRAME_CPSR 0
#define FRAME_R0 1
#define FRAME_SP 14
#define FRAME_LR 15
#define FRAME_PC 16

#define CPSR_THUMB 0x20

#define IDLE_STACK_WORDS configMINIMAL_STACK_SIZE

// Timer which measures use of the processor restarts each second.
#define ACCOUNT_TICKS 256

#define NOTIFY_NONE 0
#define NOTIFY_WAITING 1
#define NOTIFY_RECEIVED 2

/*----- Typedefs -----------------------------------------------------*/

RTOS_STATIC_CHECK(StaticTask_t, t_task);

typedef char t_levels_check[LEVELS <= 32 ? 1 : -1];
typedef char t_sp_check[offsetof(t_task, sp) == 0 ? 1 : -1];

/*----- Static variable definitions ----------------------------------*/

static t_list g_ready[LEVELS];
static uint32_t g_ready_levels;

static t_list g_timed; // Tasks with a time limit, first to end first.
static t_list g_all;
static t_list g_dead; // Deleted by themselves, still not freed.

static t_task g_main;
static t_task g_idle;
static uint32_t g_idle_stack[IDLE_STACK_WORDS] __attribute__((aligned(8)));

static volatile TickType_t g_ticks;

static bool g_started = false;

// Tasks are only changed if this is 0. One is for not having started.
static volatile uint32_t g_locked = 1;
static uint32_t g_nesting = 0;

static uint32_t g_count = 0;
static uint32_t g_number = 0;

#if configGENERATE_RUN_TIME_STATS
static uint32_t g_account_start;
static uint64_t g_account_total;
#endif

/*----- Extern variable definitions ----------------------------------*/

t_task *g_rtos_current = NULL;

// Used by IRQHandler.
extern void (*volatile g_rtos_switch)(void);

/*----- Static function prototypes -----------------------------------*/

void rtos_context_switch(t_task *from, t_task *to);
void rtos_irq_switch(void);
t_task *rtos_select_irq(void);

static void _start(void);
static void _tick(void);
static void _resume(void);

static void _ready_add(t_task *task, bool first);
static void _ready_remove(t_task *task);
static void _event_add(t_task *task);
static void _timed_add(t_task *task, TickType_t ticks);
static void _detach(t_task *task);
static void _set_level(t_task *task, uint32_t level);

static uint32_t _top_level(void);
static t_task *_select(void);
static void _switch(void);
static bool _rotate(void);
static void _account(void);
static void _check_stack(const t_task *task, const uint32_t *sp);

static void _prepare(t_task *task, const char *name, uint32_t level);
static void _prepare_stack(t_task *task, uint32_t *stack, uint32_t words,
                           TaskFunction_t function, void *parameters);
static void _add(t_task *task);
static void _reap(void);
static void _free(t_task *task);
static void _task_return(void);
static void _idle_task(void *parameters);

static t_task *_task(ConstTaskHandle_t task);
static uint32_t _level(UBaseType_t priority);
static uint32_t _clear_mask(void);

/*----- Optional functions of the program ----------------------------*/

__attribute__((weak)) void vApplicationIdleHook(void);
__attribute__((weak)) void vApplicationTickHook(void);
__attribute__((weak)) void vApplicationMallocFailedHook(void);

__attribute__((weak)) void vApplicationStackOverflowHook(TaskHandle_t task,
                                                         char *name) {
    configASSERT(!"stack overflow");
}

__attribute__((weak)) void vAssertCalled(const char *file,
                                         unsigned long line) {

    // Values are in r0 and r1 for the debugger.
    arm_irq_save();

    while (true) {
        asm volatile("" : : "r"(file), "r"(line));
    }
}

/*----- Used by other files of the scheduler -------------------------*/

void rtos_init(void) {

    static const t_knl_scheduler hooks = {
        .start = _start,
        .tick = _tick,
        .suspend = vTaskSuspendAll,
        .resume = _resume,
        .lock = rtos_kernel_lock,
        .try_lock = rtos_kernel_try_lock,
        .unlock = rtos_kernel_unlock,
        .wait = rtos_kernel_wait,
        .set = rtos_kernel_set,
        .service = rtos_kernel_service,
    };

    if (g_knl_scheduler != NULL) {
        return;
    }

    // Tasks are changed at the end of the interrupt, there must be only one.
    configASSERT(!NESTED_INTERRUPTS);

    for (uint32_t i = 0; i < LEVELS; i++) {
        list_init(&g_ready[i]);
    }
    list_init(&g_timed);
    list_init(&g_all);
    list_init(&g_dead);

    g_knl_scheduler = &hooks;
}

bool rtos_switch_needed(void) {

    // Bits above that of the current task.
    return g_locked == 0 && g_ready_levels >> g_rtos_current->level > 1;
}

void rtos_exit(uint32_t state) {

    if (rtos_switch_needed()) {

        if ((state & CPSR_MODE_MASK) != CPSR_MODE_SYS) {
            g_rtos_switch = rtos_irq_switch;

        } else if (!(state & CPSR_IRQ_MASKED)) {
            _switch();
        }
        // Inside of a critical section, it is done at its end.
    }

    arm_irq_restore(state);
}

void rtos_wait(t_list *list, bool by_priority, TickType_t ticks) {

    t_task *task = g_rtos_current;

    configASSERT(g_locked == 0 && !rtos_in_isr());

    _ready_remove(task);
    task->status = eBlocked;
    task->aborted = false;

    if (list != NULL) {
        task->list = list;
        task->ordered = by_priority;
        _event_add(task);
    }

    if (ticks != portMAX_DELAY) {
        _timed_add(task, ticks);
    }

    if (task->wanted != NULL) {
        rtos_update_priority(rtos_queue_holder(task->wanted));
    }

    _switch();
}

void rtos_wake(t_task *task) {

    _detach(task);

    task->status = eReady;
    _ready_add(task, false);
}

t_task *rtos_wake_first(t_list *list) {

    t_task *task = rtos_first(list);

    if (task != NULL) {
        rtos_wake(task);
    }

    return task;
}

void rtos_set_woken(const t_task *task, BaseType_t *woken) {

    if (woken != NULL && task != NULL && g_rtos_current != NULL &&
        task->level > g_rtos_current->level) {

        *woken = pdTRUE;
    }
}

t_task *rtos_first(const t_list *list) {

    return list_empty(list) ? NULL : TASK_OF(list->next, event);
}

TickType_t rtos_remaining(TickType_t start, TickType_t ticks) {

    if (g_rtos_current->aborted) {
        g_rtos_current->aborted = false;
        return 0;
    }

    if (ticks == portMAX_DELAY) {
        return ticks;
    }

    TickType_t elapsed = g_ticks - start;

    return elapsed < ticks ? ticks - elapsed : 0;
}

void rtos_update_priority(t_task *task) {

    // One that waits for a mutex passes its priority to who has it.
    while (task != NULL) {

        uint32_t level = task->base;

        for (const struct QueueDefinition *q = task->held; q != NULL;
             q = rtos_queue_next_held(q)) {

            uint32_t top = rtos_queue_top_level(q);

            if (top > level) {
                level = top;
            }
        }

        if (level == task->level) {
            return;
        }

        _set_level(task, level);

        task = task->wanted ? rtos_queue_holder(task->wanted) : NULL;
    }
}

/// Called by rtos_port.S when an interrupt ends in another task.
t_task *rtos_select_irq(void) {

    _check_stack(g_rtos_current, g_rtos_current->sp);

    return _select();
}

/*----- Processor ----------------------------------------------------*/

void vPortYield(void) {

    uint32_t state = arm_irq_save();

    if (g_locked == 0) {

        if (rtos_in_isr()) {
            if (_rotate() || rtos_switch_needed()) {
                g_rtos_switch = rtos_irq_switch;
            }
        } else {
            _rotate();
            _switch();
        }
    }

    arm_irq_restore(state);
}

void vPortEnterCritical(void) {

    arm_irq_save();
    g_nesting++;
}

void vPortExitCritical(void) {

    configASSERT(g_nesting);

    if (--g_nesting == 0) {
        rtos_exit(_clear_mask());
    }
}

uint32_t ulPortSetInterruptMask(void) { return arm_irq_save(); }

void vPortClearInterruptMask(uint32_t state) { rtos_exit(state); }

void vPortEnableInterrupts(void) { rtos_exit(_clear_mask()); }

/*----- Memory -------------------------------------------------------*/

// Allocator of the C library, protected by `suspend` and `resume`.

void *pvPortMalloc(size_t size) {

    void *p = malloc(size);

    if (p == NULL && vApplicationMallocFailedHook != NULL) {
        vApplicationMallocFailedHook();
    }

    return p;
}

void *pvPortCalloc(size_t count, size_t size) { return calloc(count, size); }

void vPortFree(void *p) { free(p); }

size_t xPortGetFreeHeapSize(void) {

    extern char _heap_end;

    return mallinfo().fordblks + (&_heap_end - (char *)sbrk(0));
}

/*----- Tasks --------------------------------------------------------*/

BaseType_t xTaskCreate(TaskFunction_t function, const char *name,
                       configSTACK_DEPTH_TYPE stack_words, void *parameters,
                       UBaseType_t priority, TaskHandle_t *handle) {

    // Idle task could never have the opportunity.
    _reap();

    uint32_t *stack = pvPortMalloc(stack_words * sizeof(uint32_t));
    t_task *task = pvPortMalloc(sizeof(*task));

    if (stack == NULL || task == NULL) {
        vPortFree(stack);
        vPortFree(task);
        return errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY;
    }

    _prepare(task, name, _level(priority));
    _prepare_stack(task, stack, stack_words, function, parameters);

    task->own_stack = true;
    task->own_block = true;

    if (handle != NULL) {
        *handle = task;
    }

    _add(task);

    return pdPASS;
}

TaskHandle_t xTaskCreateStatic(TaskFunction_t function, const char *name,
                               configSTACK_DEPTH_TYPE stack_words,
                               void *parameters, UBaseType_t priority,
                               StackType_t *stack, StaticTask_t *buffer) {

    t_task *task = (t_task *)buffer;

    if (stack == NULL || task == NULL) {
        return NULL;
    }

    _prepare(task, name, _level(priority));
    _prepare_stack(task, stack, stack_words, function, parameters);

    _add(task);

    return task;
}

BaseType_t xTaskGetStaticBuffers(TaskHandle_t handle, StackType_t **stack,
                                 StaticTask_t **buffer) {

    t_task *task = _task(handle);

    if (task->own_block) {
        return pdFALSE;
    }

    *stack = task->stack;
    *buffer = (StaticTask_t *)task;

    return pdTRUE;
}

void vTaskDelete(TaskHandle_t handle) {

    _reap();

    uint32_t state = arm_irq_save();
    t_task *task = _task(handle);

    configASSERT(task != &g_main && task != &g_idle);

    if (task->status == eReady) {
        _ready_remove(task);
    }
    _detach(task);

    // Its mutexes stay taken, but nobody will use its memory.
    rtos_queue_release_all(task);

    list_remove(&task->all);
    task->status = eDeleted;
    g_count--;

    if (task != g_rtos_current) {
        arm_irq_restore(state);
        _free(task);
        return;
    }

    // Stack is in use until the switch, somebody else frees it later.
    configASSERT(g_locked == 0);

    list_add_last(&g_dead, &task->all);
    _switch();
}

void vTaskDelay(TickType_t ticks) {

    if (ticks == 0) {
        vPortYield();
        return;
    }

    uint32_t state = arm_irq_save();
    rtos_wait(NULL, false, ticks);
    arm_irq_restore(state);
}

BaseType_t xTaskDelayUntil(TickType_t *previous, TickType_t increment) {

    configASSERT(increment > 0);

    uint32_t state = arm_irq_save();

    TickType_t now = g_ticks;
    TickType_t wake = *previous + increment;

    // Both of them can have passed the largest value.
    bool wait = now < *previous ? wake < *previous && wake > now
                                : wake < *previous || wake > now;

    *previous = wake;

    if (wait) {
        rtos_wait(NULL, false, wake - now);
    }

    arm_irq_restore(state);

    return wait ? pdTRUE : pdFALSE;
}

BaseType_t xTaskAbortDelay(TaskHandle_t task) {

    BaseType_t result = pdFAIL;
    uint32_t state = arm_irq_save();

    if (task->status == eBlocked) {
        // Functions which wait for an object try again until time is over.
        task->aborted = task->list != NULL;
        rtos_wake(task);
        result = pdPASS;
    }

    rtos_exit(state);

    return result;
}

UBaseType_t uxTaskPriorityGet(ConstTaskHandle_t task) {

    uint32_t level = _task(task)->level;

    return level ? level - 1 : 0;
}

UBaseType_t uxTaskPriorityGetFromISR(ConstTaskHandle_t task) {

    return uxTaskPriorityGet(task);
}

UBaseType_t uxTaskBasePriorityGet(ConstTaskHandle_t task) {

    uint32_t level = _task(task)->base;

    return level ? level - 1 : 0;
}

UBaseType_t uxTaskBasePriorityGetFromISR(ConstTaskHandle_t task) {

    return uxTaskBasePriorityGet(task);
}

void vTaskPrioritySet(TaskHandle_t handle, UBaseType_t priority) {

    uint32_t state = arm_irq_save();

    t_task *task = _task(handle);
    uint32_t before = task->level;

    task->base = _level(priority);
    rtos_update_priority(task);

    // If it is lower now, others with the same go first.
    if (task == g_rtos_current && task->level < before && g_locked == 0 &&
        !rtos_in_isr()) {

        _rotate();
        _switch();
    }

    rtos_exit(state);
}

void vTaskSuspend(TaskHandle_t handle) {

    uint32_t state = arm_irq_save();
    t_task *task = _task(handle);

    if (task->status != eSuspended) {

        if (task->status == eReady) {
            _ready_remove(task);
        }
        _detach(task);

        for (uint32_t i = 0; i < configTASK_NOTIFICATION_ARRAY_ENTRIES; i++) {
            if (task->notify_state[i] == NOTIFY_WAITING) {
                task->notify_state[i] = NOTIFY_NONE;
            }
        }

        task->status = eSuspended;

        if (task == g_rtos_current) {
            configASSERT(g_locked == 0 && !rtos_in_isr());
            _switch();
        }
    }

    arm_irq_restore(state);
}

void vTaskResume(TaskHandle_t task) { xTaskResumeFromISR(task); }

BaseType_t xTaskResumeFromISR(TaskHandle_t task) {

    BaseType_t result = pdFALSE;
    uint32_t state = arm_irq_save();

    if (task->status == eSuspended) {
        rtos_wake(task);
        result = rtos_switch_needed() ? pdTRUE : pdFALSE;
    }

    rtos_exit(state);

    return result;
}

/*----- Scheduler ----------------------------------------------------*/

void vTaskStartScheduler(void) {

    rtos_init();
    _start();
}

void vTaskEndScheduler(void) { configASSERT(!"not possible"); }

void vTaskSuspendAll(void) {

    uint32_t state = arm_irq_save();
    g_locked++;
    arm_irq_restore(state);
}

BaseType_t xTaskResumeAll(void) {

    uint32_t state = arm_irq_save();

    configASSERT(g_locked > (g_started ? 0 : 1));

    g_locked--;

    BaseType_t switched =
        rtos_switch_needed() && !(state & CPSR_IRQ_MASKED) ? pdTRUE : pdFALSE;

    rtos_exit(state);

    return switched;
}

BaseType_t xTaskGetSchedulerState(void) {

    if (!g_started) {
        return taskSCHEDULER_NOT_STARTED;
    }

    return g_locked ? taskSCHEDULER_SUSPENDED : taskSCHEDULER_RUNNING;
}

TickType_t xTaskGetTickCount(void) { return g_ticks; }

TickType_t xTaskGetTickCountFromISR(void) { return g_ticks; }

void vTaskSetTimeOutState(TimeOut_t *timeout) { timeout->start = g_ticks; }

/// True if time is over, or subtracts from `ticks` what has passed.
BaseType_t xTaskCheckForTimeOut(TimeOut_t *timeout, TickType_t *ticks) {

    uint32_t state = arm_irq_save();

    *ticks = rtos_remaining(timeout->start, *ticks);
    timeout->start = g_ticks;

    arm_irq_restore(state);

    return *ticks == 0 ? pdTRUE : pdFALSE;
}

/*----- Information --------------------------------------------------*/

TaskHandle_t xTaskGetCurrentTaskHandle(void) { return g_rtos_current; }

TaskHandle_t xTaskGetIdleTaskHandle(void) { return &g_idle; }

TaskHandle_t xTaskGetHandle(const char *name) {

    t_task *found = NULL;

    vTaskSuspendAll();

    for (t_node *n = g_all.next; n != &g_all && found == NULL; n = n->next) {

        t_task *task = TASK_OF(n, all);

        if (strncmp(task->name, name, configMAX_TASK_NAME_LEN - 1) == 0) {
            found = task;
        }
    }

    xTaskResumeAll();

    return found;
}

char *pcTaskGetName(TaskHandle_t task) { return _task(task)->name; }

eTaskState eTaskGetState(ConstTaskHandle_t handle) {

    const t_task *task = _task(handle);

    return task == g_rtos_current ? eRunning : (eTaskState)task->status;
}

UBaseType_t uxTaskGetNumberOfTasks(void) { return g_count; }

UBaseType_t uxTaskGetStackHighWaterMark(ConstTaskHandle_t handle) {

    const uint32_t *p = _task(handle)->stack;
    uint32_t words = 0;

    while (*p++ == STACK_FILL) {
        words++;
    }

    return words;
}

configSTACK_DEPTH_TYPE uxTaskGetStackHighWaterMark2(ConstTaskHandle_t task) {

    return uxTaskGetStackHighWaterMark(task);
}

void vTaskGetInfo(TaskHandle_t handle, TaskStatus_t *status,
                  BaseType_t get_stack, eTaskState state) {

    t_task *task = _task(handle);

    status->xHandle = task;
    status->pcTaskName = task->name;
    status->xTaskNumber = task->number;
    status->eCurrentState = state == eInvalid ? eTaskGetState(task) : state;
    status->uxCurrentPriority = uxTaskPriorityGet(task);
    status->uxBasePriority = uxTaskBasePriorityGet(task);
    status->ulRunTimeCounter = ulTaskGetRunTimeCounter(task);
    status->pxStackBase = task->stack;
    status->usStackHighWaterMark =
        get_stack ? uxTaskGetStackHighWaterMark(task) : 0;
}

UBaseType_t uxTaskGetSystemState(TaskStatus_t *status, UBaseType_t size,
                                 configRUN_TIME_COUNTER_TYPE *total) {

    UBaseType_t count = 0;

    // Stack of the main loop is all the free memory, too long to look at it
    // while other tasks have to wait.
    uint32_t main_free = g_started ? uxTaskGetStackHighWaterMark(&g_main) : 0;

    vTaskSuspendAll();

    if (size >= g_count) {
        for (t_node *n = g_all.next; n != &g_all; n = n->next) {

            t_task *task = TASK_OF(n, all);

            vTaskGetInfo(task, &status[count], task != &g_main, eInvalid);

            if (task == &g_main) {
                status[count].usStackHighWaterMark = main_free;
            }
            count++;
        }
    }

    if (total != NULL) {
        *total = 0;
#if configGENERATE_RUN_TIME_STATS
        uint32_t state = arm_irq_save();
        _account();
        *total = g_account_total;
        arm_irq_restore(state);
#endif
    }

    xTaskResumeAll();

    return count;
}

configRUN_TIME_COUNTER_TYPE ulTaskGetRunTimeCounter(ConstTaskHandle_t handle) {

    uint32_t state = arm_irq_save();

    _account();
    uint64_t time = _task(handle)->run_time;

    arm_irq_restore(state);

    return time;
}

configRUN_TIME_COUNTER_TYPE ulTaskGetRunTimePercent(ConstTaskHandle_t handle) {

#if configGENERATE_RUN_TIME_STATS
    uint64_t time = ulTaskGetRunTimeCounter(handle);
    uint64_t total = g_account_total / 100;

    return total ? time / total : 0;
#else
    return 0;
#endif
}

configRUN_TIME_COUNTER_TYPE ulTaskGetIdleRunTimeCounter(void) {

    return ulTaskGetRunTimeCounter(&g_idle);
}

configRUN_TIME_COUNTER_TYPE ulTaskGetIdleRunTimePercent(void) {

    return ulTaskGetRunTimePercent(&g_idle);
}

void vTaskSetThreadLocalStoragePointer(TaskHandle_t task, BaseType_t index,
                                       void *value) {

    if (index >= 0 && index < configNUM_THREAD_LOCAL_STORAGE_POINTERS) {
        _task(task)->storage[index] = value;
    }
}

void *pvTaskGetThreadLocalStoragePointer(TaskHandle_t task, BaseType_t index) {

    if (index < 0 || index >= configNUM_THREAD_LOCAL_STORAGE_POINTERS) {
        return NULL;
    }

    return _task(task)->storage[index];
}

void vTaskSetApplicationTaskTag(TaskHandle_t task, TaskHookFunction_t tag) {

    _task(task)->tag = tag;
}

TaskHookFunction_t xTaskGetApplicationTaskTag(TaskHandle_t task) {

    return _task(task)->tag;
}

TaskHookFunction_t xTaskGetApplicationTaskTagFromISR(TaskHandle_t task) {

    return _task(task)->tag;
}

BaseType_t xTaskCallApplicationTaskHook(TaskHandle_t handle, void *parameter) {

    t_task *task = _task(handle);

    return task->tag != NULL ? task->tag(parameter) : pdFAIL;
}

/*----- Notifications ------------------------------------------------*/

BaseType_t xTaskGenericNotify(TaskHandle_t task, UBaseType_t index,
                              uint32_t value, eNotifyAction action,
                              uint32_t *previous) {

    return xTaskGenericNotifyFromISR(task, index, value, action, previous,
                                     NULL);
}

BaseType_t xTaskGenericNotifyFromISR(TaskHandle_t task, UBaseType_t index,
                                     uint32_t value, eNotifyAction action,
                                     uint32_t *previous, BaseType_t *woken) {

    BaseType_t result = pdPASS;

    configASSERT(task != NULL && index < configTASK_NOTIFICATION_ARRAY_ENTRIES);

    uint32_t state = arm_irq_save();

    uint32_t *current = &task->notify_value[index];
    uint8_t before = task->notify_state[index];

    if (previous != NULL) {
        *previous = *current;
    }

    task->notify_state[index] = NOTIFY_RECEIVED;

    switch (action) {

    case eSetBits:
        *current |= value;
        break;

    case eIncrement:
        (*current)++;
        break;

    case eSetValueWithOverwrite:
        *current = value;
        break;

    case eSetValueWithoutOverwrite:
        if (before != NOTIFY_RECEIVED) {
            *current = value;
        } else {
            result = pdFAIL;
        }
        break;

    default:
        break;
    }

    if (before == NOTIFY_WAITING) {

        // Time may have run out in this same tick, then it is already ready.
        if (task->status == eBlocked) {
            rtos_wake(task);
        }
        rtos_set_woken(task, woken);
    }

    rtos_exit(state);

    return result;
}

void vTaskGenericNotifyGiveFromISR(TaskHandle_t task, UBaseType_t index,
                                   BaseType_t *woken) {

    xTaskGenericNotifyFromISR(task, index, 0, eIncrement, NULL, woken);
}

BaseType_t xTaskGenericNotifyWait(UBaseType_t index, uint32_t clear_entry,
                                  uint32_t clear_exit, uint32_t *value,
                                  TickType_t ticks) {

    BaseType_t result = pdFALSE;
    t_task *task = g_rtos_current;

    configASSERT(index < configTASK_NOTIFICATION_ARRAY_ENTRIES);

    uint32_t state = arm_irq_save();

    if (task->notify_state[index] != NOTIFY_RECEIVED && ticks) {
        task->notify_value[index] &= ~clear_entry;
        task->notify_state[index] = NOTIFY_WAITING;
        rtos_wait(NULL, false, ticks);
    }

    if (value != NULL) {
        *value = task->notify_value[index];
    }

    if (task->notify_state[index] == NOTIFY_RECEIVED) {
        task->notify_value[index] &= ~clear_exit;
        result = pdTRUE;
    }

    task->notify_state[index] = NOTIFY_NONE;

    arm_irq_restore(state);

    return result;
}

uint32_t ulTaskGenericNotifyTake(UBaseType_t index, BaseType_t clear,
                                 TickType_t ticks) {

    t_task *task = g_rtos_current;

    configASSERT(index < configTASK_NOTIFICATION_ARRAY_ENTRIES);

    uint32_t state = arm_irq_save();

    if (task->notify_value[index] == 0 && ticks) {
        task->notify_state[index] = NOTIFY_WAITING;
        rtos_wait(NULL, false, ticks);
    }

    uint32_t value = task->notify_value[index];

    if (value) {
        task->notify_value[index] = clear ? 0 : value - 1;
    }

    task->notify_state[index] = NOTIFY_NONE;

    arm_irq_restore(state);

    return value;
}

BaseType_t xTaskGenericNotifyStateClear(TaskHandle_t handle,
                                        UBaseType_t index) {

    BaseType_t result = pdFAIL;
    uint32_t state = arm_irq_save();
    t_task *task = _task(handle);

    if (task->notify_state[index] == NOTIFY_RECEIVED) {
        task->notify_state[index] = NOTIFY_NONE;
        result = pdPASS;
    }

    arm_irq_restore(state);

    return result;
}

uint32_t ulTaskGenericNotifyValueClear(TaskHandle_t handle, UBaseType_t index,
                                       uint32_t bits) {

    uint32_t state = arm_irq_save();
    t_task *task = _task(handle);

    uint32_t value = task->notify_value[index];
    task->notify_value[index] = value & ~bits;

    arm_irq_restore(state);

    return value;
}

/*----- Static function implementations ------------------------------*/

/// Main loop of the kernel becomes a task, in the stack that it already has.
static void _start(void) {

    extern uint32_t _stack_low;

    if (g_started) {
        return;
    }

    uint32_t state = arm_irq_save();

    _prepare(&g_main, "main", LEVEL_MAIN);
    g_main.stack = &_stack_low;

    _prepare(&g_idle, "IDLE", LEVEL_IDLE);
    _prepare_stack(&g_idle, g_idle_stack, IDLE_STACK_WORDS, _idle_task, NULL);

    list_add_last(&g_all, &g_main.all);
    list_add_last(&g_all, &g_idle.all);
    g_count += 2;

    // First of its list, because it is running.
    _ready_add(&g_main, true);
    _ready_add(&g_idle, false);

    g_rtos_current = &g_main;

#if configGENERATE_RUN_TIME_STATS
    g_account_start = delay_get_current_count();
#endif

    g_started = true;
    g_locked--;

    rtos_exit(state);
}

static void _tick(void) {

    uint32_t state = arm_irq_save();

    g_ticks++;

    while (!list_empty(&g_timed)) {

        t_task *task = TASK_OF(g_timed.next, state);

        if ((int32_t)(task->wake - g_ticks) > 0) {
            break;
        }
        rtos_wake(task);
    }

#if configGENERATE_RUN_TIME_STATS
    if (g_started && g_ticks % ACCOUNT_TICKS == 0) {
        _account();
    }
#endif

    if (vApplicationTickHook != NULL) {
        vApplicationTickHook();
    }

    // Tasks with the same priority take turns.
    if (g_locked == 0 && _rotate()) {
        g_rtos_switch = rtos_irq_switch;
    }

    rtos_exit(state);
}

static void _resume(void) { xTaskResumeAll(); }

static void _ready_add(t_task *task, bool first) {

    t_list *list = &g_ready[task->level];

    list_insert_before(first ? list->next : list, &task->state);

    g_ready_levels |= 1u << task->level;
}

static void _ready_remove(t_task *task) {

    list_remove(&task->state);

    if (list_empty(&g_ready[task->level])) {
        g_ready_levels &= ~(1u << task->level);
    }
}

/// Order of arrival, unless the list is by priority.
static void _event_add(t_task *task) {

    t_node *position = task->list;

    if (task->ordered) {

        position = task->list->next;

        while (position != task->list &&
               TASK_OF(position, event)->level >= task->level) {
            position = position->next;
        }
    }

    list_insert_before(position, &task->event);
}

static void _timed_add(t_task *task, TickType_t ticks) {

    // Longer ones, more than 24 days, could not be compared with others.
    if (ticks > INT32_MAX) {
        ticks = INT32_MAX;
    }

    task->wake = g_ticks + ticks;
    task->timed = true;

    t_node *position = g_timed.next;

    while (position != &g_timed &&
           (int32_t)(TASK_OF(position, state)->wake - task->wake) <= 0) {
        position = position->next;
    }

    list_insert_before(position, &task->state);
}

/// Take out of the lists where a task that is not ready can be.
static void _detach(t_task *task) {

    if (task->timed) {
        list_remove(&task->state);
        task->timed = false;
    }

    if (task->list != NULL) {
        list_remove(&task->event);
        task->list = NULL;
    }

    if (task->wanted != NULL) {

        t_task *holder = rtos_queue_holder(task->wanted);

        task->wanted = NULL;
        rtos_update_priority(holder);
    }
}

static void _set_level(t_task *task, uint32_t level) {

    if (task->status == eReady) {

        _ready_remove(task);
        task->level = level;
        _ready_add(task, task == g_rtos_current);

    } else {
        task->level = level;

        if (task->list != NULL && task->ordered) {
            list_remove(&task->event);
            _event_add(task);
        }
    }
}

/// There is always one, idle task never waits.
static uint32_t _top_level(void) { return 31 - arm_clz(g_ready_levels); }

/// Choose the task that must run, and make it the current one.
static t_task *_select(void) {

    t_task *next = TASK_OF(g_ready[_top_level()].next, state);

    if (next != g_rtos_current) {
        _account();
        g_rtos_current = next;
    }

    return next;
}

static void _switch(void) {

    t_task *from = g_rtos_current;

    _check_stack(from, __builtin_frame_address(0));

    t_task *to = _select();

    if (to != from) {

        // Each task has its own critical sections.
        uint32_t nesting = g_nesting;
        g_nesting = 0;

        rtos_context_switch(from, to);

        g_nesting = nesting;
    }
}

/// Current task goes after others with the same priority. False if none.
static bool _rotate(void) {

    t_list *list = &g_ready[g_rtos_current->level];

    if (g_rtos_current->status != eReady || list->next == list->previous) {
        return false;
    }

    list_remove(&g_rtos_current->state);
    list_add_last(list, &g_rtos_current->state);

    return true;
}

static void _account(void) {

#if configGENERATE_RUN_TIME_STATS
    if (g_started) {

        uint32_t elapsed = delay_get_elapsed_cycles(&g_account_start);

        g_account_total += elapsed;
        g_rtos_current->run_time += elapsed;
    }
#endif
}

static void _check_stack(const t_task *task, const uint32_t *sp) {

    if (sp <= task->stack || task->stack[0] != STACK_FILL) {
        vApplicationStackOverflowHook((TaskHandle_t)task, (char *)task->name);
    }
}

static void _prepare(t_task *task, const char *name, uint32_t level) {

    rtos_init();

    memset(task, 0, sizeof(*task));

    if (name != NULL) {
        strncpy(task->name, name, sizeof(task->name) - 1);
    }

    task->level = level;
    task->base = level;
    task->status = eReady;
}

/// As if it had been interrupted at the start of its function.
static void _prepare_stack(t_task *task, uint32_t *stack, uint32_t words,
                           TaskFunction_t function, void *parameters) {

    uint32_t *top = (uint32_t *)((uintptr_t)(stack + words) & ~7u);
    uint32_t *frame = top - FRAME_WORDS;
    uint32_t address = (uint32_t)function;

    for (uint32_t i = 0; i < words; i++) {
        stack[i] = STACK_FILL;
    }

    frame[FRAME_CPSR] = CPSR_MODE_SYS | (address & 1 ? CPSR_THUMB : 0);
    frame[FRAME_R0] = (uint32_t)parameters;
    frame[FRAME_SP] = (uint32_t)top;
    frame[FRAME_LR] = (uint32_t)_task_return;
    frame[FRAME_PC] = address & ~1u;

    task->stack = stack;
    task->sp = frame;
}

static void _add(t_task *task) {

    uint32_t state = arm_irq_save();

    task->number = ++g_number;
    g_count++;

    list_add_last(&g_all, &task->all);
    _ready_add(task, false);

    rtos_exit(state);
}

/// Free tasks that deleted themselves.
static void _reap(void) {

    rtos_init();

    while (true) {

        t_task *task = NULL;
        uint32_t state = arm_irq_save();

        if (!list_empty(&g_dead)) {
            task = TASK_OF(g_dead.next, all);
            list_remove(&task->all);
        }

        arm_irq_restore(state);

        if (task == NULL) {
            return;
        }

        _free(task);
    }
}

static void _free(t_task *task) {

    if (task->own_stack) {
        vPortFree(task->stack);
    }
    if (task->own_block) {
        vPortFree(task);
    }
}

/// Functions of tasks should not end, but it is clear what to do.
static void _task_return(void) { vTaskDelete(NULL); }

static void _idle_task(void *parameters) {

    while (true) {

        _reap();

        if (vApplicationIdleHook != NULL) {
            vApplicationIdleHook();
        }

        arm_wfi();
    }
}

static t_task *_task(ConstTaskHandle_t task) {

    return task != NULL ? (t_task *)task : g_rtos_current;
}

static uint32_t _level(UBaseType_t priority) {

    if (priority >= configMAX_PRIORITIES) {
        priority = configMAX_PRIORITIES - 1;
    }

    return priority + 1;
}

/// State of the processor with interrupts enabled, except inside of one.
static uint32_t _clear_mask(void) {

    uint32_t state = arm_irq_save();

    if ((state & CPSR_MODE_MASK) == CPSR_MODE_SYS) {
        state &= ~CPSR_IRQ_MASKED;
    }

    return state;
}

/*----- End of file --------------------------------------------------*/
