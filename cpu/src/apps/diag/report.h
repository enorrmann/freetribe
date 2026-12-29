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
 * @file    report.h
 *
 * @brief   Text with the results: on the screen, by MIDI and in the card.
 */

#ifndef REPORT_H
#define REPORT_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

#define REPORT_FILE "DIAG.TXT"

// Of the screen.
#define REPORT_COLUMNS 21
#define REPORT_ROWS 8

/*----- Extern function prototypes -----------------------------------*/

void report_init(void);

/// Add one line. Longer ones are cut on the screen, but not in the file.
void report(const char *format, ...) __attribute__((format(printf, 1, 2)));

/// Same, and counts as an error if `good` is false.
void report_check(bool good, const char *format, ...)
    __attribute__((format(printf, 2, 3)));

uint32_t report_errors(void);

/// Move the screen. Follows the last line if it is at the end.
void report_scroll(int32_t lines);

/// Draw what has changed. Call from the main loop.
void report_draw(void);

t_status report_save(void);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
