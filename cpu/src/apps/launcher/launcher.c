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
 * @file    launcher.c
 *
 * @brief   Choose a program of the card and start it.
 *
 * Stored inside of hacktribe, see tools/package.py, and opened from its menu.
 * Programs are the `cpu.bin` of any application, in the folder `FREETRIBE` of
 * the card with the name that the list has to show: `FREETRIBE/WAVE2.BIN`.
 *
 * Main encoder chooses, ENTER starts it and EXIT reads the card again. Power
 * button turns the device off, and with it hacktribe comes back.
 *
 * Nothing is written, neither to the card nor to flash.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "freetribe.h"

#include "csl_cp15.h"
#include "ugui.h"

#include "dev_sd.h"
#include "per_gpio.h"
#include "svc_storage.h"

/*----- Macros -------------------------------------------------------*/

#define FOLDER "FREETRIBE"
#define SUFFIX ".BIN"
#define PROGRAMS_MAX 100

#define BUTTON_ENTER 0x09
#define BUTTON_EXIT 0x0d

// Bank 7 pin 15, low while pressed.
#define GPIO_POWER_BUTTON 128

#define COLUMNS 21
#define FONT_HEIGHT 8

#define ROW_TITLE 0
#define ROW_LIST 2
#define LIST_ROWS 5
#define ROW_HELP 7

// Time to look at the socket again, and for the screen and MIDI to end.
#define PAUSE_US 200000

// Program is read here, above everything that this one uses, and then moved to
// its place by the code of handoff.S. Neither can reach the other.
#define IMAGE 0xC1000000
#define IMAGE_MAX 0xF00000
#define IMAGE_MIN 0x400
#define IMAGE_ALIGN 32

/*----- Typedefs -----------------------------------------------------*/

typedef enum {
    STATE_CARD,   // Socket is empty, or what it has was refused.
    STATE_READ,   // There is a new card.
    STATE_CHOOSE, // Waiting for the user.
    STATE_START   // Screen already says so.
} t_state;

// First words of handoff.S.
typedef struct {
    uint32_t branch;
    uint32_t magic;
    uint32_t size;
    uint32_t crc;
    uint32_t address;
} t_handoff;

/*----- Static variable definitions ----------------------------------*/

static UG_GUI g_gui;
static UG_DEVICE g_device;

static t_delay_state g_pause;

static t_state g_state = STATE_CARD;

// Neither true nor false when it has to be read again.
static int8_t g_inserted = -1;

static char g_names[PROGRAMS_MAX][STORAGE_NAME_SIZE];
static int32_t g_count = 0;
static int32_t g_chosen = 0;

static const char *g_message = "";
static bool g_changed = true;

// Written when the panel sends something.
static volatile int32_t g_steps = 0;
static volatile bool g_enter = false;
static volatile bool g_exit = false;

/*----- Extern variable definitions ----------------------------------*/

extern const uint8_t handoff_start[];
extern const uint8_t handoff_end[];

/*----- Static function prototypes -----------------------------------*/

static void _look(void);
static void _read(void);
static void _choose(void);
static const char *_start(const char *name);

static void _show(const char *message);
static void _draw(void);
static void _row(uint32_t row, const char *text, uint32_t length, bool marked);
static void _errors(void);
static uint32_t _crc(const uint8_t *data, uint32_t length);

static void _put_pixel(UG_S16 x, UG_S16 y, UG_COLOR c);
static void _encoder_callback(uint8_t index, uint8_t value);
static void _button_callback(uint8_t index, bool state);

/*----- Extern function implementations ------------------------------*/

t_status app_init(void) {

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

    ft_register_panel_callback(ENCODER_EVENT, _encoder_callback);
    ft_register_panel_callback(BUTTON_EVENT, _button_callback);

    _show("Reading card");
    ft_start_delay(&g_pause, PAUSE_US);

    return SUCCESS;
}

void app_run(void) {

    if (!per_gpio_get_indexed(GPIO_POWER_BUTTON)) {
        ft_shutdown();
    }

    _choose();
    _draw();

    if (!ft_delay(&g_pause)) {
        return;
    }

    switch (g_state) {

    case STATE_READ:
        _read();
        break;

    case STATE_START:
        // Only returns if it is not possible.
        _show(_start(g_names[g_chosen]));
        _errors();
        g_state = STATE_CHOOSE;
        break;

    default:
        _look();
        break;
    }

    ft_start_delay(&g_pause, PAUSE_US);
}

/*----- Static function implementations ------------------------------*/

/// Card can change at any time.
static void _look(void) {

    int8_t inserted = dev_sd_inserted();

    if (inserted == g_inserted) {
        return;
    }
    g_inserted = inserted;

    if (inserted) {
        // Contacts are ready the next time.
        g_state = STATE_READ;
        _show("Reading card");
    } else {
        g_state = STATE_CARD;
        g_count = 0;
        _show("Insert a card");
    }
}

static void _read(void) {

    g_state = STATE_CARD;
    g_chosen = 0;
    g_count = 0;

    if (svc_storage_mount() != SUCCESS) {
        _show(dev_sd_ready() ? "Card has no FAT" : "Card does not answer");
        _errors();
        return;
    }

    g_count = svc_storage_list(FOLDER, SUFFIX, g_names, PROGRAMS_MAX);
    g_state = STATE_CHOOSE;

    if (g_count < 0) {
        g_count = 0;
        _show("No " FOLDER " folder");
    } else {
        _show(g_count ? "" : "Nothing in " FOLDER);
    }
}

/// Use what arrived from the panel.
static void _choose(void) {

    int32_t steps = g_steps;
    bool enter = g_enter;
    bool leave = g_exit;

    if (steps == 0 && !enter && !leave) {
        return;
    }

    // Callbacks run in this same task.
    g_steps = 0;
    g_enter = false;
    g_exit = false;

    if (g_state == STATE_READ || g_state == STATE_START) {
        return;
    }

    if (leave) {
        g_inserted = -1;
        return;
    }

    if (g_state != STATE_CHOOSE || g_count == 0) {
        return;
    }

    if (steps != 0) {
        int32_t chosen = g_chosen + steps;
        int32_t last = g_count - 1;

        g_chosen = chosen < 0 ? 0 : chosen > last ? last : chosen;
        _show("");
    }

    if (enter) {
        g_state = STATE_START;
        _show("Starting");
        ft_start_delay(&g_pause, PAUSE_US);
    }
}

/// Does not return, or says why it did.
static const char *_start(const char *name) {

    static char path[sizeof(FOLDER) + 1 + STORAGE_NAME_SIZE];

    uint32_t head = handoff_end - handoff_start;
    uint8_t *image = (uint8_t *)IMAGE;
    uint8_t *program = image + head;
    uint32_t length = 0;

    snprintf(path, sizeof(path), FOLDER "/%s", name);

    int64_t size = svc_storage_size(path);

    if (size > IMAGE_MAX) {
        return "File is too large";
    }

    if (size < 0 ||
        svc_storage_load(path, program, IMAGE_MAX, &length) != SUCCESS) {
        return "Can not be read";
    }

    // Starts with an instruction that is always executed, as any of ours.
    if (length < IMAGE_MIN || program[3] >> 4 != 0xE) {
        return "Not a program";
    }

    while (length % IMAGE_ALIGN) {
        program[length++] = 0;
    }

    memcpy(image, handoff_start, head);

    t_handoff *handoff = (t_handoff *)image;

    handoff->size = length;
    handoff->crc = _crc(program, length);

    CP15DCacheClean();
    CP15ICacheFlush();

    ((void (*)(void))image)();

    return "Damaged in memory";
}

/// Line at the bottom, also sent by MIDI.
static void _show(const char *message) {

    if (message[0] && strcmp(message, g_message) != 0) {
        ft_printf("%s %s\n", message,
                  g_state == STATE_START ? g_names[g_chosen] : "");
    }

    g_message = message;
    g_changed = true;
}

/// By MIDI, everything that went wrong with the card since the last time.
static void _errors(void) {

    static uint32_t sent = 0;

    uint32_t count = dev_sd_error_count();

    if (count - sent > SD_ERRORS) {
        sent = count - SD_ERRORS;
    }

    for (; sent != count; sent++) {

        t_sd_error e;
        dev_sd_error(sent, &e);

        ft_printf("Card error %lu: CMD%u events %04lx, block %lu + %lu, "
                  "%u left, %lu kHz\n",
                  sent, e.command, e.events, e.block, e.count, e.left,
                  e.clock / 1000);
        ft_printf("  status %08lx after %u ms%s%s\n", e.card, e.answer_ms,
                  e.lost ? ", lost" : "", e.inserted ? "" : ", no card");
    }
}

static void _draw(void) {

    char text[COLUMNS * 2];

    if (!g_changed) {
        return;
    }
    g_changed = false;

    if (g_count > 0) {
        snprintf(text, sizeof(text), "FREETRIBE %7ld/%ld", g_chosen + 1,
                 g_count);
    } else {
        snprintf(text, sizeof(text), "FREETRIBE");
    }
    _row(ROW_TITLE, text, strlen(text), false);

    // Chosen one in the middle, except at both ends.
    int32_t top = g_chosen - LIST_ROWS / 2;

    if (top > g_count - LIST_ROWS) {
        top = g_count - LIST_ROWS;
    }
    if (top < 0) {
        top = 0;
    }

    for (int32_t i = 0; i < LIST_ROWS; i++) {

        int32_t k = top + i;
        const char *name = k < g_count ? g_names[k] : SUFFIX;

        _row(ROW_LIST + i, name, strlen(name) - strlen(SUFFIX),
             k == g_chosen && k < g_count);
    }

    const char *help = g_message[0] ? g_message : "ENTER to start";

    _row(ROW_HELP, help, strlen(help), false);
}

/// Writes all of the row, so it also erases what was there.
static void _row(uint32_t row, const char *text, uint32_t length, bool marked) {

    char line[COLUMNS + 1];

    if (length > COLUMNS) {
        length = COLUMNS;
    }

    memset(line, ' ', COLUMNS);
    memcpy(line, text, length);
    line[COLUMNS] = 0;

    UG_SetForecolor(marked ? C_BLACK : C_WHITE);
    UG_SetBackcolor(marked ? C_WHITE : C_BLACK);
    UG_PutString(0, row * FONT_HEIGHT, line);
}

/// Same as zlib, checked by handoff.S.
static uint32_t _crc(const uint8_t *data, uint32_t length) {

    uint32_t crc = ~0U;

    while (length--) {
        crc ^= *data++;

        for (uint32_t i = 0; i < 8; i++) {
            crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
        }
    }

    return ~crc;
}

static void _put_pixel(UG_S16 x, UG_S16 y, UG_COLOR c) {

    ft_put_pixel(x, y, !c);
}

static void _encoder_callback(uint8_t index, uint8_t value) {

    g_steps += (int8_t)value > 0 ? 1 : -1;
}

static void _button_callback(uint8_t index, bool state) {

    if (state && index == BUTTON_ENTER) {
        g_enter = true;
    }

    if (state && index == BUTTON_EXIT) {
        g_exit = true;
    }
}

/*----- End of file --------------------------------------------------*/
