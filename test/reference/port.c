// Original FreeRTOS on this kernel, only to compare it with our scheduler.

#include <malloc.h>
#include <stdbool.h>
#include <stdlib.h>
#include <unistd.h>

#include "ft_arm.h"

#include "knl_sched.h"

#include "FreeRTOS.h"

#include "task.h"

typedef struct {
    uint32_t *sp;
} t_tcb;

extern void *volatile pxCurrentTCB;
extern void (*volatile g_rtos_switch)(void);

TaskHandle_t g_reference_main;

static uint32_t g_nesting;
static bool g_started;

void rtos_context_switch(void *from, void *to);
void rtos_restore(void *unused, void *to);
void rtos_irq_switch(void);
void app_run(void);

static bool _in_isr(void) {
    uint32_t cpsr;
    __asm volatile("mrs %0, cpsr" : "=r"(cpsr));
    return (cpsr & 0x1f) != 0x1f;
}

static void _return(void) { vTaskDelete(NULL); }

StackType_t *pxPortInitialiseStack(StackType_t *top, TaskFunction_t code,
                                   void *parameters) {
    uint32_t *end = (uint32_t *)((uintptr_t)top & ~7u);
    uint32_t *frame = end - 17;
    frame[0] = 0x1f;
    frame[1] = (uint32_t)parameters;
    frame[14] = (uint32_t)end;
    frame[15] = (uint32_t)_return;
    frame[16] = (uint32_t)code;
    return frame;
}

void *rtos_select_irq(void) {
    vTaskSwitchContext();
    return pxCurrentTCB;
}

void vPortYield(void) {
    uint32_t state = arm_irq_save();
    if (_in_isr()) {
        g_rtos_switch = rtos_irq_switch;
    } else {
        void *from = pxCurrentTCB;
        vTaskSwitchContext();
        if (pxCurrentTCB != from) {
            uint32_t nesting = g_nesting;
            g_nesting = 0;
            rtos_context_switch(from, pxCurrentTCB);
            g_nesting = nesting;
        }
    }
    arm_irq_restore(state);
}

void vPortEnterCritical(void) {
    arm_irq_save();
    g_nesting++;
}

void vPortExitCritical(void) {
    if (--g_nesting == 0 && !_in_isr()) {
        arm_irq_restore(0x1f);
    }
}

uint32_t ulPortSetInterruptMask(void) { return arm_irq_save(); }

void vPortClearInterruptMask(uint32_t state) { arm_irq_restore(state); }

BaseType_t xPortStartScheduler(void) {
    arm_irq_save();
    g_nesting = 0;
    g_started = true;
    rtos_restore(NULL, pxCurrentTCB);
    return 0;
}

void vPortEndScheduler(void) {}

void *pvPortMalloc(size_t size) { return malloc(size); }
void vPortFree(void *p) { free(p); }
size_t xPortGetFreeHeapSize(void) {
    extern char _heap_end;
    return mallinfo().fordblks + (&_heap_end - (char *)sbrk(0));
}

static void _main(void *p) {
    while (true) {
        // No wait for interrupts, tests need to find it running.
        app_run();
        portMEMORY_BARRIER();
    }
}

static void _start(void) {
    xTaskCreate(_main, "main", 1024, NULL, 0, &g_reference_main);
    vTaskStartScheduler();
}

static void _tick(void) {
    if (g_started && xTaskIncrementTick()) {
        g_rtos_switch = rtos_irq_switch;
    }
}

static void _suspend(void) {
    if (g_started) {
        vTaskSuspendAll();
    }
}

static void _resume(void) {
    if (g_started) {
        xTaskResumeAll();
    }
}

__attribute__((constructor)) static void _hooks(void) {
    static const t_knl_scheduler hooks = {_start, _tick, _suspend, _resume};
    g_knl_scheduler = &hooks;
}
