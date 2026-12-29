// Tasks which use every function of the scheduler at random. What happens only
// depends on the seed: time advances when no task can run. The same program is
// built with the original FreeRTOS, and both must do exactly the same.
//
// Some things are avoided, because this scheduler does them better:
//  - Ready tasks with the same priority. One that was interrupted continues
//    first, in FreeRTOS it goes last.
//  - Time limits, or suspended tasks, in wait for a mutex. Priority of the task
//    which has it is corrected at once, and not when the other one runs.

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "csl_interrupt.h"
#include "ft_arm.h"
#include "hw_types.h"
#include "soc_AM1808.h"

#include "FreeRTOS.h"

#include "event_groups.h"
#include "message_buffer.h"
#include "queue.h"
#include "semphr.h"
#include "stream_buffer.h"
#include "task.h"
#include "timers.h"

#define WORKERS 6
#define TIMERS 3
#define ISR 0x40
#define TIMER 0x50
#define CHILD 0x60
#define STACK_WORDS 512

typedef struct {
    uint16_t tick;
    uint8_t who;
    uint8_t what;
    uint32_t result;
} t_event;

typedef struct {
    uint32_t random;
    uint32_t id;
    TaskHandle_t task;
    TickType_t last;
    volatile bool wants_mutex;
} t_worker;

extern uint8_t g_test_buffer[0x80000];

#define g_events ((t_event *)g_test_buffer)

uint32_t g_random_events;

static t_worker g_workers[WORKERS];
static uint32_t g_base[WORKERS];
static volatile uint32_t g_alive, g_children, g_low_child;
static volatile bool g_active, g_stop;
static uint32_t g_isr_random;
static TickType_t g_start;

static QueueHandle_t g_one, g_three, g_large;
static SemaphoreHandle_t g_count, g_binary, g_mutex, g_recursive;
static EventGroupHandle_t g_group;
static StreamBufferHandle_t g_stream, g_isr_stream, g_batch;
static MessageBufferHandle_t g_message;
static TimerHandle_t g_timers[TIMERS];

static uint32_t _random(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *state = x;
}

static void _log(uint32_t who, uint32_t what, uint32_t result) {
    uint32_t state = arm_irq_save();
    if (g_random_events < sizeof(g_test_buffer) / sizeof(t_event)) {
        g_events[g_random_events++] =
            (t_event){xTaskGetTickCount() - g_start, who, what, result};
    }
    arm_irq_restore(state);
}

static TickType_t _ticks(uint32_t r) {
    r &= 63;
    return r < 12 ? 0 : r == 63 ? portMAX_DELAY : r % 13 + 1;
}

static void _child(void *parameter) {
    uint32_t id = (uint32_t)parameter;
    _log(CHILD + id, 1, uxTaskPriorityGet(NULL));
    vTaskDelay(id + 1);
    _log(CHILD + id, 2, 0);
    if (id == WORKERS) {
        g_low_child = 0;
    }
    g_children--;
    vTaskDelete(NULL);
}

static void _function(void *parameter, uint32_t value) {
    _log(TIMER + 8, 1, value);
    xSemaphoreGive(g_binary);
}

static void _timer(TimerHandle_t timer) {
    uint32_t id = (uint32_t)pvTimerGetTimerID(timer);
    _log(TIMER + id, 0, xTimerIsTimerActive(timer));
    if (id == 1) {
        xEventGroupSetBits(g_group,
                           1 << ((xTaskGetTickCount() - g_start) & 7));
    } else if (id == 2) {
        uint32_t v = xTaskGetTickCount() - g_start;
        _log(TIMER + id, 1, xQueueSend(g_three, &v, 0));
    }
}

static void _step(t_worker *w) {

    uint32_t r = _random(&w->random);
    uint32_t op = r % 40;
    uint32_t value = r >> 8;
    TickType_t ticks = _ticks(_random(&w->random) >> 7);
    t_worker *other = &g_workers[(r >> 20) % WORKERS];
    QueueHandle_t queue = r >> 16 & 1 ? g_three : g_one;
    uint32_t data[3] = {0, 0, 0};
    uint32_t result = 0, more = 0;
    uint8_t bytes[40];

    memset(bytes, 0, sizeof(bytes));

    switch (op) {

    case 0:
    case 1:
        result = xQueueSend(queue, &value, ticks);
        break;
    case 2:
        result = xQueueSendToFront(queue, &value, ticks);
        break;
    case 3:
    case 4:
        result = xQueueReceive(queue, data, ticks);
        more = data[0];
        break;
    case 5:
        result = xQueuePeek(queue, data, ticks);
        more = data[0];
        break;
    case 6:
        result = xQueueOverwrite(g_one, &value);
        break;
    case 7:
        data[0] = value;
        data[1] = ~value;
        data[2] = w->id;
        result = xQueueSend(g_large, data, ticks);
        break;
    case 8:
        result = xQueueReceive(g_large, data, ticks);
        more = data[0] + data[1] + data[2];
        break;
    case 9:
        result = xSemaphoreTake(g_count, ticks);
        break;
    case 10:
        result = xSemaphoreGive(g_count);
        break;
    case 11:
        result = xSemaphoreTake(g_binary, ticks);
        break;
    case 12:
        result = xSemaphoreGive(g_binary);
        break;
    case 13:
        result = xTaskGenericNotify(other->task, 1, value & 0xffff,
                                    (value >> 16) % 5, &more);
        break;
    case 14:
        result = xTaskNotifyWaitIndexed(1, value & 0xff, value >> 8 & 0xffff,
                                        &more, ticks);
        break;
    case 15:
        result = ulTaskNotifyTakeIndexed(1, value & 1, ticks);
        break;
    case 16:
        result = xTaskNotifyStateClearIndexed(other->task, 1);
        more = ulTaskNotifyValueClearIndexed(other->task, 1, value & 0xf0);
        break;
    case 17:
        result = xEventGroupSetBits(g_group, value & 0xff);
        break;
    case 18:
        result = xEventGroupClearBits(g_group, value & 0xff);
        break;
    case 19:
    case 20:
        result = xEventGroupWaitBits(g_group, (value & 0xff) | 1,
                                     value >> 8 & 1, value >> 9 & 1, ticks);
        break;
    case 21:
        result = xEventGroupSync(g_group, 0x100 << w->id,
                                 0x100 << w->id | 0x100 << other->id, ticks);
        break;
    case 22:
    case 23:
        for (uint32_t i = 0; i < sizeof(bytes); i++) {
            bytes[i] = value + i;
        }
        if (w->id == 0) {
            result = xStreamBufferSend(g_stream, bytes, value % 30 + 1, ticks);
        } else if (w->id == 1) {
            result = xStreamBufferReceive(g_stream, bytes, value % 25 + 1,
                                          ticks);
            more = bytes[0];
        } else if (w->id == 2) {
            result = xMessageBufferSend(g_message, bytes, value % 40, ticks);
        } else if (w->id == 3) {
            result = xMessageBufferReceive(g_message, bytes,
                                           value & 0x100 ? 40 : value % 40,
                                           ticks);
            more = bytes[0] | xMessageBufferNextLengthBytes(g_message) << 8;
        } else if (w->id == 4) {
            result = xStreamBufferReceive(g_isr_stream, bytes, 40, ticks);
            more = bytes[0];
        } else {
            result = xStreamBufferReceive(g_batch, bytes, 40, ticks);
            more = bytes[0];
        }
        break;
    case 24:
    case 25:
        vTaskDelay(value % 9);
        break;
    case 26:
        if (w->last > xTaskGetTickCount() ||
            xTaskGetTickCount() - w->last > 20) {
            w->last = xTaskGetTickCount();
        }
        result = xTaskDelayUntil(&w->last, value % 7 + 1);
        more = w->last - g_start;
        break;
    case 27:
        if (!other->wants_mutex) {
            _log(w->id, 100, other->id);
            vTaskSuspend(other->task);
        }
        break;
    case 28:
    case 29:
        vTaskResume(other->task);
        break;
    case 30:
        if (other != w && !other->wants_mutex) {
            result = xTaskAbortDelay(other->task);
        }
        break;
    case 31: {
        uint32_t priority = 2 + value % 20;
        bool free = true;
        for (uint32_t i = 0; i < WORKERS; i++) {
            free = free && g_base[i] != priority;
        }
        if (free) {
            g_base[w->id] = priority;
            vTaskPrioritySet(NULL, priority);
        }
        result = uxTaskPriorityGet(NULL);
        break;
    }
    case 32:
        w->wants_mutex = true;
        result = xSemaphoreTake(g_mutex, value & 1 ? portMAX_DELAY : 0);
        w->wants_mutex = false;
        if (result) {
            _log(w->id, 101, uxTaskPriorityGet(NULL));
            vTaskDelay(value >> 1 & 3);
            more = xSemaphoreGetMutexHolder(g_mutex) == w->task;
            _log(w->id, 102, uxTaskPriorityGet(NULL));
            xSemaphoreGive(g_mutex);
        }
        break;
    case 33:
        w->wants_mutex = true;
        result = xSemaphoreTakeRecursive(g_recursive, portMAX_DELAY);
        w->wants_mutex = false;
        if (result) {
            more = xSemaphoreTakeRecursive(g_recursive, 0);
            vTaskDelay(value & 1);
            more += xSemaphoreGiveRecursive(g_recursive);
            vTaskDelay(value >> 1 & 1);
            _log(w->id, 103, uxTaskPriorityGet(NULL));
            more += xSemaphoreGiveRecursive(g_recursive);
        } else {
            more = xSemaphoreGiveRecursive(g_recursive);
        }
        break;
    case 34: {
        TimerHandle_t timer = g_timers[value % TIMERS];
        switch (value >> 4 & 7) {
        case 0:
        case 1:
        case 2:
            result = xTimerStart(timer, 0);
            break;
        case 3:
            result = xTimerStop(timer, 0);
            break;
        case 4:
            result = xTimerChangePeriod(timer, (value >> 8 & 15) + 1, 0);
            break;
        case 5:
            vTimerSetReloadMode(timer, value >> 8 & 1);
            break;
        case 6:
            result = xTimerPendFunctionCall(_function, NULL, value, 0);
            break;
        default:
            result = xTimerReset(timer, 0);
            break;
        }
        more = xTimerIsTimerActive(timer)
                   ? xTimerGetExpiryTime(timer) - g_start
                   : 0;
        break;
    }
    case 35:
        vTaskSuspendAll();
        result = xQueueSend(queue, &value, 0);
        more = xSemaphoreGive(g_binary);
        vTaskResume(other->task);
        _log(w->id, 104, eTaskGetState(other->task));
        more |= xTaskResumeAll() << 8;
        break;
    case 36:
        result = eTaskGetState(other->task);
        more = uxTaskPriorityGet(other->task);
        break;
    case 37:
        result = uxQueueMessagesWaiting(g_one) |
                 uxQueueSpacesAvailable(g_three) << 4 |
                 uxSemaphoreGetCount(g_count) << 8 |
                 uxSemaphoreGetCount(g_binary) << 12 |
                 xEventGroupGetBits(g_group) << 16;
        more = xStreamBufferBytesAvailable(g_stream) |
               xStreamBufferSpacesAvailable(g_message) << 8 |
               xStreamBufferIsFull(g_message) << 16 |
               xStreamBufferIsEmpty(g_isr_stream) << 17;
        break;
    case 38:
        taskYIELD();
        break;
    case 39:
        if (w->id == 0 && !g_low_child) {
            // Lower than all of them, but higher than the main loop.
            g_low_child = 1;
            g_children++;
            result = xTaskCreate(_child, "low", STACK_WORDS, (void *)WORKERS, 1,
                                 NULL);
        } else if (g_children < 20) {
            // Higher than all of them.
            g_children++;
            result = xTaskCreate(_child, "high", STACK_WORDS, (void *)w->id,
                                 23 + w->id, NULL);
        }
        break;
    }

    // FreeRTOS can remember that a wait was aborted, and then does not wait the
    // next time for something else.
    TimeOut_t time;
    TickType_t zero = 0;
    vTaskSetTimeOutState(&time);
    xTaskCheckForTimeOut(&time, &zero);

    _log(w->id, op, result ^ more << 4);
}

static void _worker(void *parameter) {
    t_worker *w = parameter;
    w->task = xTaskGetCurrentTaskHandle();
    while (!g_stop) {
        _step(w);
    }
    g_alive--;
    vTaskDelete(NULL);
}

// In the interrupt of the timer.
void rtos_random_tick(void) {

    if (!g_active) {
        return;
    }

    uint32_t r = _random(&g_isr_random);
    uint32_t op = r % 24;
    uint32_t value = r >> 8;
    t_worker *other = &g_workers[(r >> 20) % WORKERS];
    QueueHandle_t queue = r >> 16 & 1 ? g_three : g_one;
    BaseType_t woken = pdFALSE;
    uint32_t result = 0, more = 0;
    uint8_t bytes[12];

    switch (op) {
    case 0:
        result = xQueueSendFromISR(queue, &value, &woken);
        break;
    case 1:
        result = xQueueReceiveFromISR(queue, &more, &woken);
        break;
    case 2:
        result = xSemaphoreGiveFromISR(g_count, &woken);
        break;
    case 3:
        result = xSemaphoreGiveFromISR(g_binary, &woken);
        break;
    case 4:
        result = xSemaphoreTakeFromISR(g_count, &woken);
        break;
    case 5:
        result = xTaskGenericNotifyFromISR(other->task, 1, value & 0xffff,
                                           (value >> 16) % 5, &more, &woken);
        break;
    case 6:
        // When it takes effect is different, but nobody runs before.
        result = xEventGroupSetBitsFromISR(g_group, value & 0xff, NULL);
        break;
    case 7:
    case 8:
        memset(bytes, value, sizeof(bytes));
        result = xStreamBufferSendFromISR(g_isr_stream, bytes, value % 12 + 1,
                                          &woken);
        break;
    case 9:
        result = xTaskResumeFromISR(other->task);
        break;
    case 10:
        result = xTimerStartFromISR(g_timers[value % TIMERS], NULL);
        break;
    case 11:
        result = xTimerStopFromISR(g_timers[value % TIMERS], NULL);
        break;
    case 12:
        result = xTimerPendFunctionCallFromISR(_function, NULL, value, NULL);
        break;
    case 13:
    case 14:
        memset(bytes, value, sizeof(bytes));
        result =
            xStreamBufferSendFromISR(g_batch, bytes, value % 12 + 1, &woken);
        break;
    case 15:
        result = xQueueOverwriteFromISR(g_one, &value, &woken);
        break;
    case 16:
        vTaskNotifyGiveIndexedFromISR(other->task, 1, &woken);
        break;
    case 17:
        result = xQueuePeekFromISR(queue, &more);
        break;
    default:
        return;
    }

    _log(ISR, op, result | woken << 4 | more << 8);
}

// Interrupt of the timer, which is stopped, made by software.
static void _advance(void) {
    TickType_t now = xTaskGetTickCount();
    HWREG(SOC_AINTC_0_REGS + 0x20) = 21;
    while (xTaskGetTickCount() == now) {
    }
}

uint32_t rtos_random(uint32_t seed, uint32_t ticks) {

    g_random_events = 0;
    g_start = xTaskGetTickCount();
    g_isr_random = seed * 0x9e3779b9 | 1;
    g_stop = false;
    g_children = 0;
    g_low_child = 0;

    g_one = xQueueCreate(1, 4);
    g_three = xQueueCreate(3, 4);
    g_large = xQueueCreate(2, 12);
    g_count = xSemaphoreCreateCounting(3, 1);
    g_binary = xSemaphoreCreateBinary();
    g_mutex = xSemaphoreCreateMutex();
    g_recursive = xSemaphoreCreateRecursiveMutex();
    g_group = xEventGroupCreate();
    g_stream = xStreamBufferCreate(37, 5);
    g_isr_stream = xStreamBufferCreate(50, 10);
    g_batch = xStreamBatchingBufferCreate(50, 15);
    g_message = xMessageBufferCreate(61);

    for (uint32_t i = 0; i < TIMERS; i++) {
        g_timers[i] = xTimerCreate("timer", 3 + 4 * i, i == 1, (void *)i,
                                   _timer);
    }

    vTaskSuspendAll();
    for (uint32_t i = 0; i < WORKERS; i++) {
        t_worker *w = &g_workers[i];
        memset(w, 0, sizeof(*w));
        w->id = i;
        w->random = (seed + i * 77) * 0x85ebca6b | 1;
        w->last = xTaskGetTickCount();
        g_base[i] = 3 + i * 2;
        g_alive++;
        if (xTaskCreate(_worker, "worker", STACK_WORDS, w, g_base[i],
                        &w->task) != pdPASS) {
            return __LINE__;
        }
    }
    g_active = true;
    xTaskResumeAll();

    for (uint32_t i = 0; i < ticks; i++) {

        _advance();

        if (i % 50 == 49) {
            // Those which wait for ever.
            t_worker *w = &g_workers[i / 50 % WORKERS];
            vTaskResume(w->task);
            _log(0x70, w->id, xTaskAbortDelay(w->task));
        }
    }

    g_active = false;
    g_stop = true;

    for (uint32_t i = 0; g_alive || g_children; i++) {
        uint8_t bytes[64];
        if (i == 5000) {
            return __LINE__;
        }
        // Those which write try again until there is space.
        xStreamBufferReceive(g_stream, bytes, sizeof(bytes), 0);
        xMessageBufferReceive(g_message, bytes, sizeof(bytes), 0);
        for (uint32_t k = 0; k < WORKERS && g_alive; k++) {
            if (eTaskGetState(g_workers[k].task) == eSuspended) {
                vTaskResume(g_workers[k].task);
            } else if (eTaskGetState(g_workers[k].task) == eBlocked) {
                xTaskAbortDelay(g_workers[k].task);
            }
        }
        _advance();
    }

    for (uint32_t i = 0; i < TIMERS; i++) {
        xTimerDelete(g_timers[i], 10);
    }
    _advance();

    vQueueDelete(g_one);
    vQueueDelete(g_three);
    vQueueDelete(g_large);
    vSemaphoreDelete(g_count);
    vSemaphoreDelete(g_binary);
    vSemaphoreDelete(g_mutex);
    vSemaphoreDelete(g_recursive);
    vEventGroupDelete(g_group);
    vStreamBufferDelete(g_stream);
    vStreamBufferDelete(g_isr_stream);
    vStreamBufferDelete(g_batch);
    vMessageBufferDelete(g_message);

    return 0;
}
