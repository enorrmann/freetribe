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
 * @file    svc_background.c
 *
 * @brief   Work which services do regularly, only while they are used.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdint.h>

#include "svc_background.h"

/*----- Macros -------------------------------------------------------*/

#define TASKS_MAX 8

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

static void (*g_tasks[TASKS_MAX])(void);
static uint32_t g_count = 0;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

/*----- Extern function implementations ------------------------------*/

t_status svc_background_add(void (*task)(void)) {

    for (uint32_t i = 0; i < g_count; i++) {
        if (g_tasks[i] == task) {
            return SUCCESS;
        }
    }

    if (g_count == TASKS_MAX) {
        return ERROR;
    }

    g_tasks[g_count++] = task;

    return SUCCESS;
}

void svc_background_task(void) {

    for (uint32_t i = 0; i < g_count; i++) {
        g_tasks[i]();
    }
}

/*----- Static function implementations ------------------------------*/

/*----- End of file --------------------------------------------------*/
