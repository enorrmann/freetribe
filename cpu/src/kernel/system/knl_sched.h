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

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

/// Only one task at a time. The same one can take it again. Starts with zeros.
typedef struct {
    uint32_t memory[24]; ///< Used by the scheduler.
    void *volatile handle;
} t_knl_lock;

/// Something that one task waits for. Starts with zeros.
typedef struct {
    void *volatile task;
    volatile bool set;
} t_knl_event;

typedef struct {

    /// Main loop becomes a task, and those created before can run.
    void (*start)(void);

    /// Each millisecond, from interrupt.
    void (*tick)(void);

    /// Nobody else runs between these. Interrupts do.
    void (*suspend)(void);
    void (*resume)(void);

    void (*lock)(t_knl_lock *lock);
    bool (*try_lock)(t_knl_lock *lock);
    void (*unlock)(t_knl_lock *lock);
    void (*wait)(t_knl_event *event, uint32_t ms);
    void (*set)(t_knl_event *event);

    /// Create the task for work of the kernel in the background.
    void (*service)(void (*function)(void *));

} t_knl_scheduler;

/*----- Extern variable declarations ---------------------------------*/

/// NULL until the first task is created.
extern const t_knl_scheduler *g_knl_scheduler;

/*----- Extern function prototypes -----------------------------------*/

// Without a scheduler these do nothing, there is nobody else.

static inline void knl_suspend(void) {

    if (g_knl_scheduler != NULL) {
        g_knl_scheduler->suspend();
    }
}

static inline void knl_resume(void) {

    if (g_knl_scheduler != NULL) {
        g_knl_scheduler->resume();
    }
}

static inline void knl_lock(t_knl_lock *lock) {

    if (g_knl_scheduler != NULL) {
        g_knl_scheduler->lock(lock);
    }
}

/// False if another task has it.
static inline bool knl_try_lock(t_knl_lock *lock) {

    return g_knl_scheduler == NULL || g_knl_scheduler->try_lock(lock);
}

static inline void knl_unlock(t_knl_lock *lock) {

    if (g_knl_scheduler != NULL) {
        g_knl_scheduler->unlock(lock);
    }
}

/// Let others run until the event, or for this time. It can return before, so
/// it goes in the loop that looks if there is something to do.
static inline void knl_wait(t_knl_event *event, uint32_t ms) {

    if (g_knl_scheduler != NULL) {
        g_knl_scheduler->wait(event, ms);
    }
}

/// Can be called from interrupts.
static inline void knl_set(t_knl_event *event) {

    if (g_knl_scheduler != NULL) {
        g_knl_scheduler->set(event);
    }
}

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
