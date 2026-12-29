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
 * @file    report.c
 *
 * @brief   Text with the results: on the screen, by MIDI and in the card.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "freetribe.h"

#include "ugui.h"

#include "svc_storage.h"

#include "report.h"

/*----- Macros -------------------------------------------------------*/

#define TEXT_SIZE 0x4000
#define LINES_MAX 400
#define LINE_LENGTH 64

#define FONT_WIDTH 6
#define FONT_HEIGHT 8

/*----- Static variable definitions ----------------------------------*/

static UG_GUI g_gui;
static UG_DEVICE g_device;

static char g_text[TEXT_SIZE];
static uint32_t g_length;

// Start of each line.
static uint16_t g_lines[LINES_MAX];
static uint32_t g_count;

static uint32_t g_top;
static bool g_changed;
static uint32_t g_errors;

/*----- Static function prototypes -----------------------------------*/

static void _add(const char *mark, const char *format, va_list ap);
static uint32_t _last_top(void);
static void _put_pixel(UG_S16 x, UG_S16 y, UG_COLOR c);

/*----- Extern function implementations ------------------------------*/

void report_init(void) {

    g_device.x_dim = 128;
    g_device.y_dim = 64;
    g_device.pset = _put_pixel;

    UG_Init(&g_gui, &g_device);
    UG_DriverRegister(DRIVER_FILL_FRAME, ft_fill_frame);
    UG_FontSelect(FONT_6X8);
    UG_FontSetHSpace(0);
    UG_FontSetVSpace(0);
    UG_SetForecolor(C_WHITE);
    UG_SetBackcolor(C_BLACK);
    UG_FillScreen(C_BLACK);
}

void report(const char *format, ...) {

    va_list ap;

    va_start(ap, format);
    _add("", format, ap);
    va_end(ap);
}

void report_check(bool good, const char *format, ...) {

    va_list ap;

    if (!good) {
        g_errors++;
    }

    va_start(ap, format);
    _add(good ? "" : "!", format, ap);
    va_end(ap);
}

uint32_t report_errors(void) { return g_errors; }

void report_scroll(int32_t lines) {

    int32_t top = (int32_t)g_top + lines;
    int32_t last = _last_top();

    g_top = top < 0 ? 0 : top > last ? last : top;
    g_changed = true;
}

void report_draw(void) {

    char row[REPORT_COLUMNS + 1];

    if (!g_changed) {
        return;
    }
    g_changed = false;

    for (uint32_t i = 0; i < REPORT_ROWS; i++) {

        uint32_t length = 0;

        if (g_top + i < g_count) {

            const char *line = &g_text[g_lines[g_top + i]];

            while (length < REPORT_COLUMNS && line[length] != '\n') {
                row[length] = line[length];
                length++;
            }
        }

        // Also erases what was there.
        memset(&row[length], ' ', REPORT_COLUMNS - length);
        row[REPORT_COLUMNS] = 0;

        UG_PutString(0, i * FONT_HEIGHT, row);
    }
}

t_status report_save(void) {

    return svc_storage_save(REPORT_FILE, g_text, g_length);
}

/*----- Static function implementations ------------------------------*/

static void _add(const char *mark, const char *format, va_list ap) {

    char line[LINE_LENGTH + 3];
    bool follow = g_top == _last_top();

    int32_t length = snprintf(line, sizeof(line), "%s", mark);
    length += vsnprintf(&line[length], LINE_LENGTH - length, format, ap);

    if (length > LINE_LENGTH - 1) {
        length = LINE_LENGTH - 1;
    }
    line[length++] = '\n';
    line[length] = 0;

    ft_print(line);

    if (g_count < LINES_MAX && g_length + length <= TEXT_SIZE) {

        memcpy(&g_text[g_length], line, length);
        g_lines[g_count++] = g_length;
        g_length += length;
    }

    if (follow) {
        g_top = _last_top();
    }
    g_changed = true;
}

static uint32_t _last_top(void) {

    return g_count > REPORT_ROWS ? g_count - REPORT_ROWS : 0;
}

static void _put_pixel(UG_S16 x, UG_S16 y, UG_COLOR c) {

    ft_put_pixel(x, y, !c);
}

/*----- End of file --------------------------------------------------*/
