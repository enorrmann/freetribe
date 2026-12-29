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
 * @file    libc_syscalls.c
 *
 * @brief   Implementation of Newlib stub functions.
 */

/*----- Includes -----------------------------------------------------*/

#include <sys/stat.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knl_sched.h"
#include "svc_midi.h"

#include <unistd.h>

#include <errno.h>

/// TODO: This is suggested Embcosm docs, but breaks build in Debian container.
/// https://www.embecosm.com/appnotes/ean9/ean9-howto-newlib-1.0.html
//
// #undef errno
// extern int errno;

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

/*----- Extern variable definitions ----------------------------------*/

const t_knl_scheduler *g_knl_scheduler = NULL;

/*----- Static function prototypes -----------------------------------*/

/*----- Extern function implementations ------------------------------*/

// https://www.embecosm.com/appnotes/ean9/ean9-howto-newlib-1.0.html
void *_sbrk(int nbytes) {

    // Limits of heap section, defined by linker script.
    extern char _heap_start;
    extern char _heap_end;

    static char *heap_ptr = &_heap_start;

    if (nbytes > &_heap_end - heap_ptr) {
        errno = ENOMEM;
        return (void *)-1;
    }

    void *base = heap_ptr;
    heap_ptr += nbytes;

    return base;
}

// Memory allocator is used by all tasks.

void __malloc_lock(struct _reent *reent) {

    if (g_knl_scheduler != NULL) {
        g_knl_scheduler->suspend();
    }
}

void __malloc_unlock(struct _reent *reent) {

    if (g_knl_scheduler != NULL) {
        g_knl_scheduler->resume();
    }
}

int _write(int file, char *buffer, int length) {

    int result = 0;

    // We only handle stdout and stderr.
    if ((file != STDOUT_FILENO) && (file != STDERR_FILENO)) {

        errno = EBADF;
        return -1;
    }

    while (length--) {

        svc_midi_send_byte(*buffer++);
        result++;
    }

    return result;
}

int _close(int file) { return -1; }

int _fstat(int file, struct stat *st) {
    st->st_mode = S_IFCHR;
    return 0;
}

int _isatty(int file) { return 1; }

int _lseek(int file, int ptr, int dir) { return 0; }

int _read(int file, char *ptr, int len) { return 0; }

int _getpid(void) { return 1; }

int _kill(int pid, int sig) {
    errno = EINVAL;
    return -1;
}

void _exit(int status) {

    while (true)
        ;
}

/*----- Static function implementations ------------------------------*/

/*----- End of file --------------------------------------------------*/
