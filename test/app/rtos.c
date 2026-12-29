// Tests of the scheduler. Each function is called by name from test_kernel.py,
// on the main loop, and returns 0 or the number of the line that failed. They
// use the interface of FreeRTOS, so all but the last ones run on it too.

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ft_arm.h"

#include "svc_clock.h"
#include "svc_delay.h"

#include "FreeRTOS.h"

#include "event_groups.h"
#include "message_buffer.h"
#include "queue.h"
#include "semphr.h"
#include "stream_buffer.h"
#include "task.h"
#include "timers.h"

#define STACK 512

#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            return __LINE__;                                                   \
        }                                                                      \
    } while (0)

// In other tasks, first one stays.
#define EXPECT(x)                                                              \
    do {                                                                       \
        if (!(x) && !g_failed) {                                               \
            g_failed = __LINE__;                                               \
        }                                                                      \
    } while (0)

void rtos_random_tick(void);
uint32_t rtos_registers(uint32_t seed, uint32_t loops);

const char *volatile g_assert_file;
volatile uint32_t g_assert_line;
volatile uint32_t g_failed;

char g_order[64];
static volatile uint32_t g_length;

static void _mark(char c) {
    uint32_t state = arm_irq_save();
    if (g_length < sizeof(g_order) - 1) {
        g_order[g_length++] = c;
        g_order[g_length] = 0;
    }
    arm_irq_restore(state);
}

static bool _marks(const char *want) {
    bool same = strcmp(g_order, want) == 0;
    if (same) {
        g_length = 0;
        g_order[0] = 0;
    }
    return same;
}

void vAssertCalled(const char *file, unsigned long line) {
    g_assert_file = file;
    g_assert_line = line;
    arm_irq_save();
    while (true) {
    }
}

static void (*volatile g_tick_hook)(void);

void vApplicationTickHook(void) {
    rtos_random_tick();
    if (g_tick_hook) {
        g_tick_hook();
    }
}

static TaskHandle_t _task(TaskFunction_t function, uint32_t priority,
                          uint32_t parameter) {
    TaskHandle_t task = NULL;
    xTaskCreate(function, "test", STACK, (void *)parameter, priority, &task);
    return task;
}

// Creation, order, deletion.

static void _once(void *p) {
    _mark((uint32_t)p);
    vTaskDelete(NULL);
}

static void _forever(void *p) {
    while (true) {
        _mark((uint32_t)p);
        vTaskSuspend(NULL);
    }
}

uint32_t rtos_tasks(void) {

    static StaticTask_t block;
    static StackType_t stack[STACK];

    // Memory of the first ones stays in the allocator.
    _task(_once, 2, 'x');
    vTaskDelay(2);
    CHECK(_marks("x"));

    uint32_t count = uxTaskGetNumberOfTasks();
    size_t memory = xPortGetFreeHeapSize();

    CHECK(xTaskGetSchedulerState() == taskSCHEDULER_RUNNING);

    vTaskSuspendAll();
    CHECK(xTaskGetSchedulerState() == taskSCHEDULER_SUSPENDED);
    _task(_once, 2, 'a');
    _task(_once, 4, 'b');
    _task(_once, 3, 'c');
    _task(_once, 4, 'd');
    CHECK(uxTaskGetNumberOfTasks() == count + 4);
    CHECK(_marks(""));
    CHECK(xTaskResumeAll() == pdTRUE);
    CHECK(_marks("bdca"));

    TaskHandle_t task = NULL;
    CHECK(xTaskCreate(_forever, "a name that is long", STACK, (void *)'f', 5,
                      &task) == pdPASS);
    CHECK(_marks("f"));
    CHECK(strcmp(pcTaskGetName(task), "a name that is ") == 0);
    CHECK(xTaskGetHandle("a name that is ") == task);
    CHECK(xTaskGetHandle("nobody") == NULL);
    CHECK(eTaskGetState(task) == eSuspended);
    CHECK(eTaskGetState(xTaskGetCurrentTaskHandle()) == eRunning);
    CHECK(uxTaskPriorityGet(task) == 5);
    vTaskResume(task);
    CHECK(_marks("f"));
    vTaskPrioritySet(task, 0);
    CHECK(uxTaskPriorityGet(task) == 0);
    vTaskPrioritySet(task, 6);
    vTaskSetThreadLocalStoragePointer(task, 1, &task);
    CHECK(pvTaskGetThreadLocalStoragePointer(task, 1) == &task);
    CHECK(pvTaskGetThreadLocalStoragePointer(task, 0) == NULL);
    uint32_t high = uxTaskGetStackHighWaterMark(task);
    CHECK(high > STACK / 2 && high < STACK - 17);
    vTaskDelete(task);

    CHECK(xTaskCreateStatic(_once, "s", STACK, (void *)'s', 3, stack, &block) ==
          (TaskHandle_t)&block);
    CHECK(_marks("s"));

    vTaskDelay(3); // Idle task frees memory.
    CHECK(uxTaskGetNumberOfTasks() == count);
    CHECK(xPortGetFreeHeapSize() == memory);

    CHECK(xTaskCreate(_once, "big", 0x8000000 / 4, NULL, 2, &task) ==
          errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY);

    return 0;
}

// Time.

static volatile uint32_t g_work[4];
static volatile bool g_stop;

static void _busy(void *p) {
    while (!g_stop) {
        g_work[(uint32_t)p]++;
    }
    vTaskDelete(NULL);
}

static void _periodic(void *p) {

    uint32_t start = delay_get_current_count();
    TickType_t last = xTaskGetTickCount();
    TickType_t first = last;

    for (uint32_t i = 1; i <= 20; i++) {
        EXPECT(xTaskDelayUntil(&last, 5) == pdTRUE);
        EXPECT(xTaskGetTickCount() == first + 5 * i);
        g_work[3]++;
    }
    // 100 ms at 150 MHz, first tick was already in progress.
    uint32_t us = delay_get_elapsed_cycles(&start) / 150;
    EXPECT(us > 98900 && us < 100100);

    vTaskDelay(20);
    EXPECT(xTaskDelayUntil(&last, 5) == pdFALSE);
    EXPECT(last == first + 105);
    vTaskDelete(NULL);
}

uint32_t rtos_time(void) {

    uint32_t start = delay_get_current_count();
    vTaskDelay(10);
    uint32_t us = delay_get_elapsed_cycles(&start) / 150;
    CHECK(us > 8900 && us < 10100);

    g_failed = 0;
    g_stop = false;
    memset((void *)g_work, 0, sizeof(g_work));

    // Three share the processor, one of them has more priority and little to
    // do, main loop has none.
    _task(_periodic, 6, 0);
    vTaskSuspendAll();
    for (uint32_t i = 0; i < 3; i++) {
        _task(_busy, 2, i);
    }
    vTaskPrioritySet(NULL, 5);
    xTaskResumeAll();
    vTaskDelay(150);
    g_stop = true;
    vTaskPrioritySet(NULL, 0);
    vTaskDelay(3);

    CHECK(!g_failed);
    CHECK(g_work[3] == 20);
    uint32_t total = g_work[0] + g_work[1] + g_work[2];
    for (uint32_t i = 0; i < 3; i++) {
        CHECK(g_work[i] > total / 3 * 9 / 10 && g_work[i] < total / 3 * 11 / 10);
    }

    return 0;
}

// Registers are the same after others have run.

static volatile uint32_t g_running;

static void _registers(void *p) {
    EXPECT(rtos_registers((uint32_t)p * 0x11111111, 3000) == 0);
    g_running--;
    vTaskDelete(NULL);
}

static void _switching(void *p) {
    while (g_running) {
        vTaskDelay(1);
    }
    vTaskDelete(NULL);
}

uint32_t rtos_context(void) {
    g_failed = 0;
    g_running = 4;
    vTaskSuspendAll();
    for (uint32_t i = 0; i < 4; i++) {
        _task(_registers, 0, 3 + i);
    }
    _task(_switching, 3, 0);
    xTaskResumeAll();
    CHECK(rtos_registers(0x87654321, 3000) == 0);
    while (g_running) {
        vTaskDelay(1);
    }
    vTaskDelay(2);
    CHECK(!g_failed);
    return 0;
}

// Priority of who has a mutex.

static SemaphoreHandle_t g_first, g_second;

static void _wait_first(void *p) {
    EXPECT(xSemaphoreTake(g_first, (TickType_t)p) == pdFALSE);
    _mark('t');
    vTaskDelete(NULL);
}

static void _take_first(void *p) {
    EXPECT(xSemaphoreTake(g_first, portMAX_DELAY) == pdTRUE);
    _mark((uint32_t)p);
    EXPECT(xSemaphoreGive(g_first) == pdTRUE);
    vTaskDelete(NULL);
}

uint32_t rtos_mutex(void) {

    g_failed = 0;
    g_first = xSemaphoreCreateMutex();
    CHECK(uxSemaphoreGetCount(g_first) == 1);
    CHECK(xSemaphoreTake(g_first, 0) == pdTRUE);
    CHECK(xSemaphoreGetMutexHolder(g_first) == xTaskGetCurrentTaskHandle());
    CHECK(xSemaphoreTake(g_first, 2) == pdFALSE);
    CHECK(uxTaskPriorityGet(NULL) == 0);

    _task(_wait_first, 7, 5);
    CHECK(uxTaskPriorityGet(NULL) == 7);
    CHECK(uxTaskBasePriorityGet(NULL) == 0);
    _task(_take_first, 4, '4');
    _task(_take_first, 6, '6');
    _task(_take_first, 5, '5');
    CHECK(uxTaskPriorityGet(NULL) == 7);
    vTaskPrioritySet(NULL, 1); // Only the base.
    CHECK(uxTaskPriorityGet(NULL) == 7);
    vTaskPrioritySet(NULL, 0);
    vTaskDelay(8);
    CHECK(_marks("t"));
    CHECK(uxTaskPriorityGet(NULL) == 6);
    CHECK(xSemaphoreGive(g_first) == pdTRUE);
    CHECK(uxTaskPriorityGet(NULL) == 0);
    CHECK(_marks("654"));
    vTaskDelay(1);
    CHECK(xSemaphoreGive(g_first) == pdFALSE);
    vSemaphoreDelete(g_first);
    CHECK(!g_failed);

    SemaphoreHandle_t r = xSemaphoreCreateRecursiveMutex();
    CHECK(xSemaphoreGiveRecursive(r) == pdFALSE);
    CHECK(xSemaphoreTakeRecursive(r, 0) && xSemaphoreTakeRecursive(r, 0));
    CHECK(xSemaphoreGiveRecursive(r) && uxSemaphoreGetCount(r) == 0);
    CHECK(xSemaphoreGiveRecursive(r) && uxSemaphoreGetCount(r) == 1);
    CHECK(xSemaphoreGiveRecursive(r) == pdFALSE);
    vSemaphoreDelete(r);
    return 0;
}

// Text for people.

char g_list_text[600], g_stats_text[600];

uint32_t rtos_lists(void) {

    memset(g_list_text, 'z', sizeof(g_list_text));
    vTaskListTasks(g_list_text, 30);
    CHECK(strlen(g_list_text) < 30 && g_list_text[30] == 'z');

    vTaskListTasks(g_list_text, sizeof(g_list_text));
    CHECK(strstr(g_list_text, "IDLE") && strchr(g_list_text, 'X'));
    CHECK(strstr(g_list_text, "\r\n"));
    vTaskGetRunTimeStatistics(g_stats_text, sizeof(g_stats_text));
    CHECK(strstr(g_stats_text, "IDLE") && strchr(g_stats_text, '%'));
    return 0;
}

// Everything at the same time, interrupted at any point.

static QueueHandle_t g_queue;
static SemaphoreHandle_t g_lock, g_signal;
static StreamBufferHandle_t g_stream;
static EventGroupHandle_t g_group;
static volatile uint32_t g_shared, g_sent, g_received, g_signals, g_taken;
static volatile uint32_t g_locked, g_loops, g_timer_calls;
static uint8_t g_next_byte, g_expected_byte;

static void _stress_isr(void) {

    BaseType_t woken = pdFALSE;
    uint8_t bytes[7];

    g_signals++;
    xSemaphoreGiveFromISR(g_signal, &woken);

    for (uint32_t i = 0; i < sizeof(bytes); i++) {
        bytes[i] = g_next_byte + i;
    }
    g_next_byte += xStreamBufferSendFromISR(g_stream, bytes, sizeof(bytes),
                                            &woken);
    portYIELD_FROM_ISR(woken);
}

static void _no_isr(void) {}

static void _producer(void *p) {
    uint32_t id = (uint32_t)p;
    for (uint32_t i = 0; !g_stop; i++) {
        uint32_t item[2] = {id << 24 | i, ~(id << 24 | i)};
        if (xQueueSend(g_queue, item, id) == pdTRUE) {
            xSemaphoreTake(g_lock, portMAX_DELAY);
            g_sent++;
            xSemaphoreGive(g_lock);
        }
        if (id == 2 || i % 8 == 0) {
            vTaskDelay(1);
        }
    }
    g_running--;
    vTaskDelete(NULL);
}

static void _consumer(void *p) {
    uint32_t item[2];
    while (g_running > (uint32_t)p || uxQueueMessagesWaiting(g_queue)) {
        if (xQueueReceive(g_queue, item, 2) == pdTRUE) {
            EXPECT(item[0] == ~item[1]);
            taskENTER_CRITICAL();
            g_received++;
            taskEXIT_CRITICAL();
        }
    }
    g_running--;
    vTaskDelete(NULL);
}

static void _signalled(void *p) {
    uint8_t bytes[16];
    while (!g_stop) {
        if (xSemaphoreTake(g_signal, 5) == pdTRUE) {
            g_taken++;
        }
        size_t n = xStreamBufferReceive(g_stream, bytes, sizeof(bytes), 0);
        for (size_t i = 0; i < n; i++) {
            EXPECT(bytes[i] == g_expected_byte);
            g_expected_byte++;
        }
        xEventGroupSetBits(g_group, 1);
    }
    g_running--;
    vTaskDelete(NULL);
}

static void _memory(void *p) {
    uint32_t random = (uint32_t)p * 0x9e3779b9;
    uint8_t *block[8] = {NULL};
    uint32_t size[8] = {0};
    while (!g_stop) {
        random = random * 1664525 + 1013904223;
        uint32_t i = random >> 29, n = (random >> 16 & 0xff) + 1;
        if (block[i]) {
            for (uint32_t k = 0; k < size[i]; k++) {
                EXPECT(block[i][k] == (uint8_t)(size[i] + k));
            }
            free(block[i]);
            block[i] = NULL;
        } else if ((block[i] = malloc(n)) != NULL) {
            size[i] = n;
            for (uint32_t k = 0; k < n; k++) {
                block[i][k] = n + k;
            }
        }
        if ((random >> 8 & 15) == 0) {
            xEventGroupWaitBits(g_group, 1, pdTRUE, pdTRUE, 2);
        }
        // Not atomic, only correct if the mutex works.
        xSemaphoreTake(g_lock, portMAX_DELAY);
        EXPECT(g_locked == 0);
        g_locked = (uint32_t)p;
        g_shared++;
        g_loops++;
        EXPECT(g_locked == (uint32_t)p);
        g_locked = 0;
        xSemaphoreGive(g_lock);
        if ((uint32_t)p == 3 && (random >> 12 & 15) == 0) {
            vTaskDelay(1);
        }
    }
    for (uint32_t i = 0; i < 8; i++) {
        free(block[i]);
    }
    g_running--;
    vTaskDelete(NULL);
}

static void _stress_timer(TimerHandle_t timer) {
    g_timer_calls++;
    _task(_once, 9, 'o');
}

uint32_t rtos_stress(uint32_t ms) {

    g_failed = 0;
    g_stop = false;
    g_shared = g_sent = g_received = g_signals = g_taken = 0;
    g_locked = g_loops = g_timer_calls = 0;
    g_next_byte = g_expected_byte = 0;

    g_queue = xQueueCreate(4, 8);
    g_lock = xSemaphoreCreateMutex();
    g_signal = xSemaphoreCreateCounting(1000, 0);
    g_stream = xStreamBufferCreate(100, 1);
    g_group = xEventGroupCreate();
    TimerHandle_t timer = xTimerCreate("t", 7, pdTRUE, NULL, _stress_timer);

    uint32_t tasks = uxTaskGetNumberOfTasks();

    g_running = 8;
    vTaskSuspendAll();
    _task(_producer, 2, 1);
    _task(_producer, 4, 2);
    _task(_consumer, 3, 6);
    _task(_consumer, 1, 5);
    _task(_signalled, 8, 0);
    _task(_memory, 0, 1);
    _task(_memory, 0, 2);
    _task(_memory, 1, 3);
    xTaskResumeAll();
    xTimerStart(timer, 0);

    clock_init();
    clock_register_callback(_stress_isr);

    TickType_t start = xTaskGetTickCount();
    uint32_t mine = 0;
    vTaskPrioritySet(NULL, 5);
    while (xTaskGetTickCount() - start < ms) {
        xSemaphoreTake(g_lock, portMAX_DELAY);
        g_shared++;
        mine++;
        xSemaphoreGive(g_lock);
        vTaskDelay(1);
    }

    clock_register_callback(_no_isr);
    xTimerDelete(timer, 100);
    g_stop = true;
    for (uint32_t i = 0; g_running; i++) {
        CHECK(i < 1000);
        vTaskDelay(1);
    }
    vTaskPrioritySet(NULL, 0);
    vTaskDelay(5);

    CHECK(!g_failed);
    CHECK(uxTaskGetNumberOfTasks() == tasks);
    CHECK(g_shared == g_loops + mine && mine);
    CHECK(g_received == g_sent && g_sent > ms);
    CHECK(g_signals == g_taken + uxSemaphoreGetCount(g_signal));
    CHECK(g_signals > ms * 3 / 2);
    CHECK(g_timer_calls >= ms / 7 - 1);

    vQueueDelete(g_queue);
    vSemaphoreDelete(g_lock);
    vSemaphoreDelete(g_signal);
    vStreamBufferDelete(g_stream);
    vEventGroupDelete(g_group);
    g_length = 0;
    g_order[0] = 0;
    return 0;
}

// Not the same as FreeRTOS from here.

static void _take_both(void *p) {
    EXPECT(xSemaphoreTake(g_second, portMAX_DELAY));
    _mark('b');
    EXPECT(xSemaphoreTake(g_first, portMAX_DELAY));
    _mark('c');
    xSemaphoreGive(g_first);
    xSemaphoreGive(g_second);
    vTaskDelete(NULL);
}

static void _take_second(void *p) {
    EXPECT(xSemaphoreTake(g_second, portMAX_DELAY));
    _mark('d');
    xSemaphoreGive(g_second);
    vTaskDelete(NULL);
}

uint32_t rtos_mutex_chain(void) {

    g_failed = 0;
    g_first = xSemaphoreCreateMutex();
    g_second = xSemaphoreCreateMutex();

    // Main has the first, a task has the second and waits for the first,
    // another one waits for the second. Main gets priority of the last one.
    xSemaphoreTake(g_first, 0);
    TaskHandle_t both = _task(_take_both, 3, 0);
    CHECK(uxTaskPriorityGet(NULL) == 3);
    TaskHandle_t last = _task(_take_second, 9, 0);
    CHECK(uxTaskPriorityGet(NULL) == 9);
    CHECK(uxTaskPriorityGet(both) == 9);
    vTaskPrioritySet(last, 11);
    CHECK(uxTaskPriorityGet(NULL) == 11);
    vTaskSuspend(last);
    CHECK(uxTaskPriorityGet(NULL) == 3);
    vTaskResume(last);
    CHECK(uxTaskPriorityGet(NULL) == 11);
    xSemaphoreGive(g_first);
    CHECK(uxTaskPriorityGet(NULL) == 0);
    CHECK(_marks("bcd"));

    // Two at once, returned in the same order.
    xSemaphoreTake(g_first, 0);
    xSemaphoreTake(g_second, 0);
    _task(_take_first, 6, '1');
    _task(_take_second, 4, 0);
    CHECK(uxTaskPriorityGet(NULL) == 6);
    xSemaphoreGive(g_first);
    CHECK(uxTaskPriorityGet(NULL) == 4);
    xSemaphoreGive(g_second);
    CHECK(uxTaskPriorityGet(NULL) == 0);
    CHECK(_marks("1d"));
    CHECK(!g_failed);
    vSemaphoreDelete(g_first);
    vSemaphoreDelete(g_second);
    return 0;
}

static volatile uint32_t g_overflows;
static uint32_t g_guard[64 + 128];

void vApplicationStackOverflowHook(TaskHandle_t task, char *name) {
    g_overflows++;
}

static void _overflow(void *p) {
    volatile uint32_t local[80];
    for (uint32_t i = 0; i < 80; i++) {
        local[i] = i;
    }
    vTaskDelay(1);
    vTaskDelete(NULL);
}

uint32_t rtos_overflow(void) {
    static StaticTask_t block;
    g_overflows = 0;
    xTaskCreateStatic(_overflow, "over", 64, NULL, 3, g_guard + 128, &block);
    vTaskDelay(3);
    CHECK(g_overflows);
    return 0;
}

static void _critical(void *p) {
    while (!g_stop) {
        taskENTER_CRITICAL();
        taskEXIT_CRITICAL();
        uint32_t state = arm_irq_save();
        arm_irq_restore(state);
        EXPECT(!(state & 0x80));
        g_work[0]++;
    }
    vTaskDelete(NULL);
}

// Critical section and suspended scheduler leave the change for the end.
uint32_t rtos_sections(void) {

    g_failed = 0;
    TaskHandle_t task = _task(_forever, 4, 'f');
    CHECK(_marks("f"));
    taskENTER_CRITICAL();
    taskENTER_CRITICAL();
    vTaskResume(task);
    _mark('1');
    taskEXIT_CRITICAL();
    _mark('2');
    taskEXIT_CRITICAL();
    CHECK(_marks("12f"));
    vTaskSuspendAll();
    vTaskSuspendAll();
    vTaskResume(task);
    CHECK(xTaskResumeAll() == pdFALSE);
    _mark('3');
    CHECK(xTaskResumeAll() == pdTRUE);
    CHECK(_marks("3f"));

    // Time does not stop.
    TickType_t now = xTaskGetTickCount();
    vTaskSuspendAll();
    delay_block_us(5000);
    CHECK(xTaskGetTickCount() - now >= 4);
    xTaskResumeAll();
    vTaskDelete(task);

    // One that waits inside of a section does not stop the others.
    g_stop = false;
    g_work[0] = 0;
    _task(_critical, 0, 0);
    taskENTER_CRITICAL();
    vTaskDelay(3);
    CHECK(g_work[0]);
    uint32_t state = arm_irq_save();
    CHECK(state & 0x80);
    taskEXIT_CRITICAL();
    state = arm_irq_save();
    CHECK(!(state & 0x80));
    arm_irq_restore(state);
    g_stop = true;
    vTaskDelay(2);
    CHECK(!g_failed);
    return 0;
}

// Cost, counted from outside: marks around each operation.

__attribute__((noinline)) void rtos_probe(uint32_t point) {
    asm volatile("" : : "r"(point));
}

static void _echo(void *p) {
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        rtos_probe(2);
    }
}

uint32_t rtos_cost(void) {
    TaskHandle_t task = _task(_echo, 4, 0);
    SemaphoreHandle_t lock = xSemaphoreCreateMutex();
    for (uint32_t i = 0; i < 4; i++) {
        rtos_probe(0);
        rtos_probe(1);
        xTaskNotifyGive(task);
        rtos_probe(3);
        xSemaphoreTake(lock, 0);
        xSemaphoreGive(lock);
        rtos_probe(4);
    }
    vTaskDelete(task);
    vSemaphoreDelete(lock);
    return 0;
}

// Tasks made in app_init(), kernel must start them.

volatile uint32_t g_make_tasks = 0x80000000; // In .data, changed before boot.
volatile uint32_t g_made_runs;

static void _made(void *p) {
    while (true) {
        g_made_runs++;
        vTaskDelay(10);
    }
}

void rtos_app_init(void) {
    if (g_make_tasks & 1) {
        _task(_made, 3, 0);
    }
}

static volatile uint32_t g_load;

static void _load(void *p) {
    while (true) {
        for (uint32_t i = 0; i < 200 * (uint32_t)p; i++) {
            g_load++;
        }
        vTaskDelay((uint32_t)p);
    }
}

// Tasks that run while other services are tested.
uint32_t rtos_load(void) {
    vTaskStartScheduler();
    _task(_load, 5, 1);
    _task(_load, 9, 3);
    return 0;
}
