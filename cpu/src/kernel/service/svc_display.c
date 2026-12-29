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
 * @file    svc_display.c
 *
 * @brief   Configuration and handling for LCD.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "dev_lcd.h"

#include "ft_error.h"
#include "svc_delay.h"
#include "svc_display.h"
#include "svc_event.h"

/*----- Macros -------------------------------------------------------*/

#define FRAME_BUF_LEN 0x400
#define LCD_COLUMNS 0x80
#define LCD_ROWS 0x40
#define LCD_PAGES 0x8

/*----- Typedefs -----------------------------------------------------*/

typedef enum {
    STATE_ASSERT_RESET,
    STATE_RELEASE_RESET,
    STATE_INIT,
    STATE_RUN,
    STATE_ERROR
} t_display_task_state;

/*----- Static variable definitions ----------------------------------*/

// Aligned, compared and copied one word at a time.
static uint8_t g_frame_buffer_a[FRAME_BUF_LEN] __attribute__((aligned(4)));
static uint8_t g_frame_buffer_b[FRAME_BUF_LEN] __attribute__((aligned(4)));

// One bit for each page written since it was last compared.
static uint32_t g_dirty_pages;

/*----- Extern variable definitions ----------------------------------*/

static t_status _display_init(void);
static bool _page_update(uint32_t page_index);

static void _pixel_listener(const t_event *event);
static void _frame_listener(const t_event *event);

/*----- Static function prototypes -----------------------------------*/

/*----- Extern function implementations ------------------------------*/

void svc_display_task(void) {

    static t_display_task_state state = STATE_ASSERT_RESET;

    static t_delay_state reset_delay;

    static uint8_t page_index;

    switch (state) {

    case STATE_ASSERT_RESET:

        dev_lcd_reset(true);

        delay_start(&reset_delay, 5);

        state = STATE_RELEASE_RESET;
        break;

    case STATE_RELEASE_RESET:
        // Hold in reset for 5 us.
        if (delay_us(&reset_delay)) {
            dev_lcd_reset(false);

            delay_start(&reset_delay, 5);

            state = STATE_INIT;
        }
        break;

    // Initialise LCD task.
    case STATE_INIT:
        // Wait 5 us after reset released.
        if (delay_us(&reset_delay)) {

            if (error_check(_display_init()) == SUCCESS) {
                state = STATE_RUN;
            }
        } // Remain in INIT state until initialisation successful.
        break;

    case STATE_RUN:
        // Send at most one page per task invocation.
        for (int i = 0; i < LCD_PAGES && g_dirty_pages; i++) {

            uint32_t page = page_index;
            page_index = (page_index + 1) & (LCD_PAGES - 1);

            if (g_dirty_pages & (1 << page)) {

                g_dirty_pages &= ~(1 << page);

                // Often redrawn with the same content.
                if (_page_update(page)) {
                    dev_lcd_set_page(page,
                                     g_frame_buffer_b + page * LCD_COLUMNS);
                    break;
                }
            }
        }
        break;

    case STATE_ERROR:
        error_check(UNRECOVERABLE_ERROR);
        break;

    default:
        /// TODO: Record unhandled state.
        if (error_check(UNHANDLED_STATE_ERROR) != SUCCESS) {
            state = STATE_ERROR;
        }
        break;
    }
}

void svc_display_put_pixel(uint16_t pos_x, uint16_t pos_y, bool state) {

    if (pos_x >= LCD_COLUMNS || pos_y >= LCD_ROWS) {
        return;
    }

    uint32_t page = pos_y >> 3;
    uint8_t *byte = &g_frame_buffer_a[pos_x + (page << 7)];
    uint8_t bit = 1 << (pos_y & 7);

    *byte = state ? *byte | bit : *byte & ~bit;

    g_dirty_pages |= 1 << page;
}

/*
 * Fill rectangle, end coordinates are included.
 *
 * As before, state is inverted with respect to `svc_display_put_pixel`:
 * true clears the bits and false sets them.
 */
int8_t svc_display_fill_frame(uint16_t x_start, uint16_t y_start,
                              uint16_t x_end, uint16_t y_end, bool state) {

    if (x_end >= LCD_COLUMNS) {
        x_end = LCD_COLUMNS - 1;
    }
    if (y_end >= LCD_ROWS) {
        y_end = LCD_ROWS - 1;
    }
    if (x_start > x_end || y_start > y_end) {
        return -1;
    }

    uint32_t page_start = y_start >> 3;
    uint32_t page_end = y_end >> 3;

    for (uint32_t page = page_start; page <= page_end; page++) {

        // Only touch rows inside rectangle.
        uint8_t mask = 0xff;

        if (page == page_start) {
            mask &= 0xff << (y_start & 7);
        }
        if (page == page_end) {
            mask &= 0xff >> (7 - (y_end & 7));
        }

        uint8_t *row = &g_frame_buffer_a[page << 7];

        if (mask == 0xff) {
            memset(row + x_start, state ? 0x00 : 0xff, x_end - x_start + 1);

        } else {
            for (uint32_t x = x_start; x <= x_end; x++) {
                row[x] = state ? row[x] & ~mask : row[x] | mask;
            }
        }

        g_dirty_pages |= 1 << page;
    }

    return 0;
}

void svc_display_set_contrast(uint8_t contrast) {

    dev_lcd_set_contrast(contrast);
}

/*----- Static function implementations ------------------------------*/

static t_status _display_init(void) {

    uint8_t *page_buffer;
    uint8_t page_index;

    dev_lcd_init();

    svc_event_subscribe(SVC_EVENT_PUT_PIXEL, _pixel_listener);
    svc_event_subscribe(SVC_EVENT_FILL_FRAME, _frame_listener);

    for (page_index = 0; page_index < 8; page_index++) {

        page_buffer = g_frame_buffer_b + page_index * LCD_COLUMNS;
        dev_lcd_set_page(page_index, page_buffer);
    }

    return SUCCESS;
}

// Copy changes to back buffer, true if page has to be sent.
static bool _page_update(uint32_t page_index) {

    uint32_t *front =
        (uint32_t *)(g_frame_buffer_a + page_index * LCD_COLUMNS);
    uint32_t *back = (uint32_t *)(g_frame_buffer_b + page_index * LCD_COLUMNS);

    uint32_t changed = 0;

    for (int i = 0; i < LCD_COLUMNS / 4; i++) {

        uint32_t word = front[i];

        changed |= word ^ back[i];
        back[i] = word;
    }

    return changed != 0;
}

static void _pixel_listener(const t_event *event) {

    const t_pixel *pixel = (const t_pixel *)event->data;

    svc_display_put_pixel(pixel->x, pixel->y, pixel->state);
}

static void _frame_listener(const t_event *event) {

    const t_frame *frame = (const t_frame *)event->data;

    svc_display_fill_frame(frame->x_start, frame->y_start, frame->x_end,
                           frame->y_end, frame->state);
}

/*----- End of file --------------------------------------------------*/
