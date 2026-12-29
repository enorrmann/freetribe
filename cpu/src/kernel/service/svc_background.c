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

#include "knl_sched.h"

#include "svc_background.h"

/*----- Macros -------------------------------------------------------*/

#define TASKS_MAX 8

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

static void (*g_tasks[TASKS_MAX])(void);
static volatile uint32_t g_count = 0;

static t_knl_lock g_lock;
static volatile bool g_has_task = false;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static bool _add(void (*task)(void));
static void _start_task(void);
static void _task(void *parameters);
static void _run(void);

/*----- Extern function implementations ------------------------------*/

t_status svc_background_add(void (*task)(void)) {

    knl_lock(&g_lock);
    bool added = _add(task);
    knl_unlock(&g_lock);

    _start_task();

    return added ? SUCCESS : ERROR;
}

void svc_background_task(void) {

    if (g_count) {

        _start_task();

        if (!g_has_task) {
            _run();
        }
    }
}

/*----- Static function implementations ------------------------------*/

static bool _add(void (*task)(void)) {

    for (uint32_t i = 0; i < g_count; i++) {
        if (g_tasks[i] == task) {
            return true;
        }
    }

    if (g_count == TASKS_MAX) {
        return false;
    }

    g_tasks[g_count] = task;
    g_count++;

    return true;
}

/// If the app has tasks this gets its own, and does not depend on when the
/// main loop can run.
static void _start_task(void) {

    if (g_knl_scheduler != NULL && !g_has_task) {

        knl_suspend();

        if (!g_has_task) {
            g_has_task = true;
            g_knl_scheduler->service(_task);
        }

        knl_resume();
    }
}

static void _task(void *parameters) {

    while (true) {
        _run();
        knl_wait(NULL, 1);
    }
}

static void _run(void) {

    for (uint32_t i = 0; i < g_count; i++) {
        g_tasks[i]();
    }
}

/*----- End of file --------------------------------------------------*/
