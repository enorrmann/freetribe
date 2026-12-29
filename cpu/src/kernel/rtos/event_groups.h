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
 * @file    event_groups.h
 *
 * @brief   Wait for several events. Interface of FreeRTOS.
 */

#ifndef EVENT_GROUPS_H
#define EVENT_GROUPS_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include "FreeRTOS.h"

#include "timers.h"

/*----- Macros -------------------------------------------------------*/

#define xEventGroupClearBitsFromISR(group, bits)                               \
    ((void)xEventGroupClearBits((group), (bits)), pdPASS)
#define xEventGroupGetBits(group) xEventGroupClearBits((group), 0)
#define xEventGroupGetBitsFromISR(group) xEventGroupClearBits((group), 0)

/*----- Typedefs -----------------------------------------------------*/

struct EventGroupDef_t;
typedef struct EventGroupDef_t *EventGroupHandle_t;

/// Highest 8 bits are reserved, as in FreeRTOS.
typedef TickType_t EventBits_t;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

EventGroupHandle_t xEventGroupCreate(void);
EventGroupHandle_t xEventGroupCreateStatic(StaticEventGroup_t *buffer);
BaseType_t xEventGroupGetStaticBuffer(EventGroupHandle_t group,
                                      StaticEventGroup_t **buffer);
void vEventGroupDelete(EventGroupHandle_t group);

EventBits_t xEventGroupWaitBits(EventGroupHandle_t group, EventBits_t bits,
                                BaseType_t clear_on_exit, BaseType_t wait_all,
                                TickType_t ticks);
EventBits_t xEventGroupSetBits(EventGroupHandle_t group, EventBits_t bits);
EventBits_t xEventGroupClearBits(EventGroupHandle_t group, EventBits_t bits);
EventBits_t xEventGroupSync(EventGroupHandle_t group, EventBits_t set,
                            EventBits_t wait, TickType_t ticks);

/// Made at once, there is no need for the task of timers.
BaseType_t xEventGroupSetBitsFromISR(EventGroupHandle_t group,
                                     EventBits_t bits, BaseType_t *woken);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
