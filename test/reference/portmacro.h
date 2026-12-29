// Port of the original FreeRTOS for tests, with the switch of rtos_port.S.

#ifndef PORTMACRO_H
#define PORTMACRO_H

#include <stdint.h>

#define portCHAR char
#define portFLOAT float
#define portDOUBLE double
#define portLONG long
#define portSHORT short
#define portSTACK_TYPE uint32_t
#define portBASE_TYPE long

typedef portSTACK_TYPE StackType_t;
typedef long BaseType_t;
typedef unsigned long UBaseType_t;
typedef uint32_t TickType_t;

#define portMAX_DELAY ((TickType_t)0xffffffffUL)
#define portTICK_TYPE_IS_ATOMIC 1
#define portSTACK_GROWTH (-1)
#define portTICK_PERIOD_MS ((TickType_t)1000 / configTICK_RATE_HZ)
#define portBYTE_ALIGNMENT 8
#define portNOP() __asm volatile("nop")
#define portMEMORY_BARRIER() __asm volatile("" : : : "memory")

void vPortYield(void);
void vPortEnterCritical(void);
void vPortExitCritical(void);
uint32_t ulPortSetInterruptMask(void);
void vPortClearInterruptMask(uint32_t state);

#define portYIELD() vPortYield()
#define portYIELD_FROM_ISR(x)                                                  \
    do {                                                                       \
        if (x) {                                                               \
            vPortYield();                                                      \
        }                                                                      \
    } while (0)
#define portEND_SWITCHING_ISR(x) portYIELD_FROM_ISR(x)

#define portDISABLE_INTERRUPTS() ((void)ulPortSetInterruptMask())
#define portENABLE_INTERRUPTS() vPortClearInterruptMask(0x1f)
#define portENTER_CRITICAL() vPortEnterCritical()
#define portEXIT_CRITICAL() vPortExitCritical()
#define portSET_INTERRUPT_MASK_FROM_ISR() ulPortSetInterruptMask()
#define portCLEAR_INTERRUPT_MASK_FROM_ISR(x) vPortClearInterruptMask(x)

#define portTASK_FUNCTION_PROTO(function, parameters)                          \
    void function(void *parameters)
#define portTASK_FUNCTION(function, parameters) void function(void *parameters)

#endif
