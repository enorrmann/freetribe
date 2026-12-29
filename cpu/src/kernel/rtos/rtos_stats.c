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
 * @file    rtos_stats.c
 *
 * @brief   Tables of tasks as text.
 */

/*----- Includes -----------------------------------------------------*/

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "FreeRTOS.h"

#include "task.h"

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static TaskStatus_t *_get(UBaseType_t *count, uint64_t *total);

/*----- Extern function implementations ------------------------------*/

/// Name, state, priority, words of stack never used, and number. Those which
/// do not fit are left out.
void vTaskListTasks(char *buffer, size_t size) {

    static const char states[] = "XRBSD?";

    UBaseType_t count;
    TaskStatus_t *status = _get(&count, NULL);

    *buffer = '\0';

    for (UBaseType_t i = 0; i < count; i++) {

        size_t length = snprintf(
            buffer, size, "%-*s\t%c\t%u\t%u\t%u\r\n",
            configMAX_TASK_NAME_LEN - 1, status[i].pcTaskName,
            states[status[i].eCurrentState],
            (unsigned int)status[i].uxCurrentPriority,
            (unsigned int)status[i].usStackHighWaterMark,
            (unsigned int)status[i].xTaskNumber);

        if (length >= size) {
            *buffer = '\0';
            break;
        }
        buffer += length;
        size -= length;
    }

    vPortFree(status);
}

/// Name, milliseconds that it has run, and percentage of the total.
void vTaskGetRunTimeStatistics(char *buffer, size_t size) {

    UBaseType_t count;
    uint64_t total;
    TaskStatus_t *status = _get(&count, &total);

    *buffer = '\0';

    for (UBaseType_t i = 0; i < count; i++) {

        uint64_t time = status[i].ulRunTimeCounter;

        size_t length =
            snprintf(buffer, size, "%-*s\t%lu\t\t%lu%%\r\n",
                     configMAX_TASK_NAME_LEN - 1, status[i].pcTaskName,
                     (unsigned long)(time / 150000),
                     (unsigned long)(total ? time * 100 / total : 0));

        if (length >= size) {
            *buffer = '\0';
            break;
        }
        buffer += length;
        size -= length;
    }

    vPortFree(status);
}

/*----- Static function implementations ------------------------------*/

static TaskStatus_t *_get(UBaseType_t *count, uint64_t *total) {

    UBaseType_t size = uxTaskGetNumberOfTasks();
    TaskStatus_t *status = pvPortMalloc(size * sizeof(*status));

    *count = status ? uxTaskGetSystemState(status, size, total) : 0;

    return status;
}

/*----- End of file --------------------------------------------------*/
