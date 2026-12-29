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
 * @file    knl_sched.h
 *
 * @brief   What the kernel needs from the scheduler, if the app has tasks.
 *
 * Nothing refers to the scheduler directly, so apps without tasks do not have
 * it in their image.
 */

#ifndef KNL_SCHED_H
#define KNL_SCHED_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

typedef struct {

    /// Main loop becomes a task, and those created before can run.
    void (*start)(void);

    /// Each millisecond, from interrupt.
    void (*tick)(void);

    /// Nobody else runs between these. Interrupts do.
    void (*suspend)(void);
    void (*resume)(void);

} t_knl_scheduler;

/*----- Extern variable declarations ---------------------------------*/

/// NULL until the first task is created.
extern const t_knl_scheduler *g_knl_scheduler;

/*----- Extern function prototypes -----------------------------------*/

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
