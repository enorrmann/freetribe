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
 * @file    timers.h
 *
 * @brief   Functions called at a given time. Interface of FreeRTOS.
 */

#ifndef TIMERS_H
#define TIMERS_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include "FreeRTOS.h"

#include "task.h"

/*----- Macros -------------------------------------------------------*/

#define tmrCOMMAND_EXECUTE_CALLBACK ((BaseType_t)-1)
#define tmrCOMMAND_START ((BaseType_t)1)
#define tmrCOMMAND_RESET ((BaseType_t)2)
#define tmrCOMMAND_STOP ((BaseType_t)3)
#define tmrCOMMAND_CHANGE_PERIOD ((BaseType_t)4)
#define tmrCOMMAND_DELETE ((BaseType_t)5)

#define xTimerStart(timer, ticks)                                              \
    xTimerGenericCommandFromTask((timer), tmrCOMMAND_START,                    \
                                 xTaskGetTickCount(), NULL, (ticks))
#define xTimerStop(timer, ticks)                                               \
    xTimerGenericCommandFromTask((timer), tmrCOMMAND_STOP, 0U, NULL, (ticks))
#define xTimerChangePeriod(timer, period, ticks)                               \
    xTimerGenericCommandFromTask((timer), tmrCOMMAND_CHANGE_PERIOD, (period),  \
                                 NULL, (ticks))
#define xTimerDelete(timer, ticks)                                             \
    xTimerGenericCommandFromTask((timer), tmrCOMMAND_DELETE, 0U, NULL, (ticks))
#define xTimerReset(timer, ticks)                                              \
    xTimerGenericCommandFromTask((timer), tmrCOMMAND_RESET,                    \
                                 xTaskGetTickCount(), NULL, (ticks))

#define xTimerStartFromISR(timer, woken)                                       \
    xTimerGenericCommandFromISR((timer), tmrCOMMAND_START,                     \
                                xTaskGetTickCountFromISR(), (woken), 0U)
#define xTimerStopFromISR(timer, woken)                                        \
    xTimerGenericCommandFromISR((timer), tmrCOMMAND_STOP, 0, (woken), 0U)
#define xTimerChangePeriodFromISR(timer, period, woken)                        \
    xTimerGenericCommandFromISR((timer), tmrCOMMAND_CHANGE_PERIOD, (period),   \
                                (woken), 0U)
#define xTimerResetFromISR(timer, woken)                                       \
    xTimerGenericCommandFromISR((timer), tmrCOMMAND_RESET,                     \
                                xTaskGetTickCountFromISR(), (woken), 0U)

/*----- Typedefs -----------------------------------------------------*/

struct tmrTimerControl;
typedef struct tmrTimerControl *TimerHandle_t;

typedef void (*TimerCallbackFunction_t)(TimerHandle_t timer);

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

TimerHandle_t xTimerCreate(const char *name, TickType_t period,
                           BaseType_t reload, void *id,
                           TimerCallbackFunction_t callback);
TimerHandle_t xTimerCreateStatic(const char *name, TickType_t period,
                                 BaseType_t reload, void *id,
                                 TimerCallbackFunction_t callback,
                                 StaticTimer_t *buffer);

BaseType_t xTimerGetStaticBuffer(TimerHandle_t timer, StaticTimer_t **buffer);

BaseType_t xTimerGenericCommandFromTask(TimerHandle_t timer,
                                        BaseType_t command, TickType_t value,
                                        BaseType_t *woken, TickType_t ticks);
BaseType_t xTimerGenericCommandFromISR(TimerHandle_t timer, BaseType_t command,
                                       TickType_t value, BaseType_t *woken,
                                       TickType_t ticks);
BaseType_t xTimerPendFunctionCall(PendedFunction_t function, void *parameter,
                                  uint32_t value, TickType_t ticks);
BaseType_t xTimerPendFunctionCallFromISR(PendedFunction_t function,
                                         void *parameter, uint32_t value,
                                         BaseType_t *woken);

BaseType_t xTimerIsTimerActive(TimerHandle_t timer);
void *pvTimerGetTimerID(TimerHandle_t timer);
void vTimerSetTimerID(TimerHandle_t timer, void *id);
const char *pcTimerGetName(TimerHandle_t timer);
void vTimerSetReloadMode(TimerHandle_t timer, BaseType_t reload);
BaseType_t xTimerGetReloadMode(TimerHandle_t timer);
UBaseType_t uxTimerGetReloadMode(TimerHandle_t timer);
TickType_t xTimerGetPeriod(TimerHandle_t timer);
TickType_t xTimerGetExpiryTime(TimerHandle_t timer);
TaskHandle_t xTimerGetTimerDaemonTaskHandle(void);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
