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
 * @file    task.h
 *
 * @brief   Tasks and notifications. Interface of FreeRTOS.
 */

#ifndef INC_TASK_H
#define INC_TASK_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include "FreeRTOS.h"

/*----- Macros -------------------------------------------------------*/

#define tskIDLE_PRIORITY ((UBaseType_t)0U)
#define tskNO_AFFINITY ((UBaseType_t)-1)
#define tskDEFAULT_INDEX_TO_NOTIFY 0

#define taskSCHEDULER_SUSPENDED ((BaseType_t)0)
#define taskSCHEDULER_NOT_STARTED ((BaseType_t)1)
#define taskSCHEDULER_RUNNING ((BaseType_t)2)

#define taskYIELD() portYIELD()
#define taskENTER_CRITICAL() portENTER_CRITICAL()
#define taskEXIT_CRITICAL() portEXIT_CRITICAL()
#define taskENTER_CRITICAL_FROM_ISR() portSET_INTERRUPT_MASK_FROM_ISR()
#define taskEXIT_CRITICAL_FROM_ISR(state)                                      \
    portCLEAR_INTERRUPT_MASK_FROM_ISR(state)
#define taskDISABLE_INTERRUPTS() portDISABLE_INTERRUPTS()
#define taskENABLE_INTERRUPTS() portENABLE_INTERRUPTS()

#define vTaskDelayUntil(previous, increment)                                   \
    ((void)xTaskDelayUntil((previous), (increment)))

#define xTaskNotifyIndexed(task, index, value, action)                         \
    xTaskGenericNotify((task), (index), (value), (action), NULL)
#define xTaskNotifyAndQueryIndexed(task, index, value, action, previous)       \
    xTaskGenericNotify((task), (index), (value), (action), (previous))
#define xTaskNotifyIndexedFromISR(task, index, value, action, woken)           \
    xTaskGenericNotifyFromISR((task), (index), (value), (action), NULL, (woken))
#define xTaskNotifyAndQueryIndexedFromISR(task, index, value, action,          \
                                          previous, woken)                     \
    xTaskGenericNotifyFromISR((task), (index), (value), (action), (previous),  \
                              (woken))
#define xTaskNotifyWaitIndexed(index, clear_entry, clear_exit, value, ticks)   \
    xTaskGenericNotifyWait((index), (clear_entry), (clear_exit), (value),      \
                           (ticks))
#define xTaskNotifyGiveIndexed(task, index)                                    \
    xTaskGenericNotify((task), (index), 0, eIncrement, NULL)
#define vTaskNotifyGiveIndexedFromISR(task, index, woken)                      \
    vTaskGenericNotifyGiveFromISR((task), (index), (woken))
#define ulTaskNotifyTakeIndexed(index, clear, ticks)                           \
    ulTaskGenericNotifyTake((index), (clear), (ticks))
#define xTaskNotifyStateClearIndexed(task, index)                              \
    xTaskGenericNotifyStateClear((task), (index))
#define ulTaskNotifyValueClearIndexed(task, index, bits)                       \
    ulTaskGenericNotifyValueClear((task), (index), (bits))

#define xTaskNotify(task, value, action)                                       \
    xTaskNotifyIndexed((task), tskDEFAULT_INDEX_TO_NOTIFY, (value), (action))
#define xTaskNotifyAndQuery(task, value, action, previous)                     \
    xTaskNotifyAndQueryIndexed((task), tskDEFAULT_INDEX_TO_NOTIFY, (value),    \
                               (action), (previous))
#define xTaskNotifyFromISR(task, value, action, woken)                         \
    xTaskNotifyIndexedFromISR((task), tskDEFAULT_INDEX_TO_NOTIFY, (value),     \
                              (action), (woken))
#define xTaskNotifyAndQueryFromISR(task, value, action, previous, woken)       \
    xTaskNotifyAndQueryIndexedFromISR((task), tskDEFAULT_INDEX_TO_NOTIFY,      \
                                      (value), (action), (previous), (woken))
#define xTaskNotifyWait(clear_entry, clear_exit, value, ticks)                 \
    xTaskNotifyWaitIndexed(tskDEFAULT_INDEX_TO_NOTIFY, (clear_entry),          \
                           (clear_exit), (value), (ticks))
#define xTaskNotifyGive(task)                                                  \
    xTaskNotifyGiveIndexed((task), tskDEFAULT_INDEX_TO_NOTIFY)
#define vTaskNotifyGiveFromISR(task, woken)                                    \
    vTaskNotifyGiveIndexedFromISR((task), tskDEFAULT_INDEX_TO_NOTIFY, (woken))
#define ulTaskNotifyTake(clear, ticks)                                         \
    ulTaskNotifyTakeIndexed(tskDEFAULT_INDEX_TO_NOTIFY, (clear), (ticks))
#define xTaskNotifyStateClear(task)                                            \
    xTaskNotifyStateClearIndexed((task), tskDEFAULT_INDEX_TO_NOTIFY)
#define ulTaskNotifyValueClear(task, bits)                                     \
    ulTaskNotifyValueClearIndexed((task), tskDEFAULT_INDEX_TO_NOTIFY, (bits))

/*----- Typedefs -----------------------------------------------------*/

struct tskTaskControlBlock;
typedef struct tskTaskControlBlock *TaskHandle_t;
typedef const struct tskTaskControlBlock *ConstTaskHandle_t;

typedef BaseType_t (*TaskHookFunction_t)(void *);

typedef enum {
    eRunning = 0,
    eReady,
    eBlocked,
    eSuspended,
    eDeleted,
    eInvalid
} eTaskState;

typedef enum {
    eNoAction = 0,
    eSetBits,
    eIncrement,
    eSetValueWithOverwrite,
    eSetValueWithoutOverwrite
} eNotifyAction;

typedef struct {
    TickType_t start;
} TimeOut_t;

typedef struct {
    TaskHandle_t xHandle;
    const char *pcTaskName;
    UBaseType_t xTaskNumber;
    eTaskState eCurrentState;
    UBaseType_t uxCurrentPriority;
    UBaseType_t uxBasePriority;
    configRUN_TIME_COUNTER_TYPE ulRunTimeCounter; ///< Cycles of 150 MHz.
    StackType_t *pxStackBase;
    configSTACK_DEPTH_TYPE usStackHighWaterMark;
} TaskStatus_t;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

BaseType_t xTaskCreate(TaskFunction_t function, const char *name,
                       configSTACK_DEPTH_TYPE stack_words, void *parameters,
                       UBaseType_t priority, TaskHandle_t *task);
BaseType_t xTaskGetStaticBuffers(TaskHandle_t task, StackType_t **stack,
                                 StaticTask_t **buffer);
TaskHandle_t xTaskCreateStatic(TaskFunction_t function, const char *name,
                               configSTACK_DEPTH_TYPE stack_words,
                               void *parameters, UBaseType_t priority,
                               StackType_t *stack, StaticTask_t *buffer);
void vTaskDelete(TaskHandle_t task);

void vTaskDelay(TickType_t ticks);
BaseType_t xTaskDelayUntil(TickType_t *previous, TickType_t increment);
BaseType_t xTaskAbortDelay(TaskHandle_t task);

UBaseType_t uxTaskPriorityGet(ConstTaskHandle_t task);
UBaseType_t uxTaskPriorityGetFromISR(ConstTaskHandle_t task);
UBaseType_t uxTaskBasePriorityGet(ConstTaskHandle_t task);
UBaseType_t uxTaskBasePriorityGetFromISR(ConstTaskHandle_t task);
void vTaskPrioritySet(TaskHandle_t task, UBaseType_t priority);

void vTaskSuspend(TaskHandle_t task);
void vTaskResume(TaskHandle_t task);
BaseType_t xTaskResumeFromISR(TaskHandle_t task);

void vTaskStartScheduler(void);
void vTaskEndScheduler(void);
void vTaskSuspendAll(void);
BaseType_t xTaskResumeAll(void);
BaseType_t xTaskGetSchedulerState(void);

TickType_t xTaskGetTickCount(void);
TickType_t xTaskGetTickCountFromISR(void);
void vTaskSetTimeOutState(TimeOut_t *timeout);
BaseType_t xTaskCheckForTimeOut(TimeOut_t *timeout, TickType_t *ticks);

TaskHandle_t xTaskGetCurrentTaskHandle(void);
TaskHandle_t xTaskGetIdleTaskHandle(void);
TaskHandle_t xTaskGetHandle(const char *name);
char *pcTaskGetName(TaskHandle_t task);
eTaskState eTaskGetState(ConstTaskHandle_t task);
UBaseType_t uxTaskGetNumberOfTasks(void);
UBaseType_t uxTaskGetStackHighWaterMark(ConstTaskHandle_t task);
configSTACK_DEPTH_TYPE uxTaskGetStackHighWaterMark2(ConstTaskHandle_t task);
void vTaskGetInfo(TaskHandle_t task, TaskStatus_t *status,
                  BaseType_t get_stack, eTaskState state);
UBaseType_t uxTaskGetSystemState(TaskStatus_t *status, UBaseType_t size,
                                 configRUN_TIME_COUNTER_TYPE *total);
configRUN_TIME_COUNTER_TYPE ulTaskGetRunTimeCounter(ConstTaskHandle_t task);
configRUN_TIME_COUNTER_TYPE ulTaskGetRunTimePercent(ConstTaskHandle_t task);
configRUN_TIME_COUNTER_TYPE ulTaskGetIdleRunTimeCounter(void);
configRUN_TIME_COUNTER_TYPE ulTaskGetIdleRunTimePercent(void);

/// Tables as text. Buffer needs about 48 bytes for each task.
void vTaskListTasks(char *buffer, size_t size);
void vTaskGetRunTimeStatistics(char *buffer, size_t size);
#define vTaskList(buffer) vTaskListTasks((buffer), 0xffff)
#define vTaskGetRunTimeStats(buffer) vTaskGetRunTimeStatistics((buffer), 0xffff)

void vTaskSetThreadLocalStoragePointer(TaskHandle_t task, BaseType_t index,
                                       void *value);
void *pvTaskGetThreadLocalStoragePointer(TaskHandle_t task, BaseType_t index);
void vTaskSetApplicationTaskTag(TaskHandle_t task, TaskHookFunction_t tag);
TaskHookFunction_t xTaskGetApplicationTaskTag(TaskHandle_t task);
TaskHookFunction_t xTaskGetApplicationTaskTagFromISR(TaskHandle_t task);
BaseType_t xTaskCallApplicationTaskHook(TaskHandle_t task, void *parameter);

BaseType_t xTaskGenericNotify(TaskHandle_t task, UBaseType_t index,
                              uint32_t value, eNotifyAction action,
                              uint32_t *previous);
BaseType_t xTaskGenericNotifyFromISR(TaskHandle_t task, UBaseType_t index,
                                     uint32_t value, eNotifyAction action,
                                     uint32_t *previous, BaseType_t *woken);
void vTaskGenericNotifyGiveFromISR(TaskHandle_t task, UBaseType_t index,
                                   BaseType_t *woken);
BaseType_t xTaskGenericNotifyWait(UBaseType_t index, uint32_t clear_entry,
                                  uint32_t clear_exit, uint32_t *value,
                                  TickType_t ticks);
uint32_t ulTaskGenericNotifyTake(UBaseType_t index, BaseType_t clear,
                                 TickType_t ticks);
BaseType_t xTaskGenericNotifyStateClear(TaskHandle_t task, UBaseType_t index);
uint32_t ulTaskGenericNotifyValueClear(TaskHandle_t task, UBaseType_t index,
                                       uint32_t bits);

// Optional, defined by the program.
void vApplicationIdleHook(void);
void vApplicationTickHook(void);
void vApplicationMallocFailedHook(void);
void vApplicationStackOverflowHook(TaskHandle_t task, char *name);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
