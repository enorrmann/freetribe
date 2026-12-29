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
 * @file    diag.c
 *
 * @brief   Measure on the device everything that is in doubt.
 *
 * Results go to the screen, to `DIAG.TXT` in the card, and by MIDI as text
 * inside of SysEx messages. Lines that start with `!` are errors.
 *
 * Any encoder moves the text. When it ends, the device is a sound card for the
 * computer, and changes of unknown pins are added to the text. Any button
 * saves it again. The power button turns the device off.
 *
 * Nothing is written outside of the card. Flash is only read: the first time
 * all of it is copied to `FLASH.BIN`, after that it is compared with the copy.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "freetribe.h"

#include "measure.h"
#include "report.h"

/*----- Macros -------------------------------------------------------*/

// Between measures, for the screen and for MIDI to send the text.
#define PAUSE_US 100000

// Bank 7 pin 15, low while pressed.
#define GPIO_POWER_BUTTON 128

/*----- Static variable definitions ----------------------------------*/

static t_delay_state g_pause;
static bool g_finished = false;
static volatile bool g_save = false;

/*----- Extern variable definitions ----------------------------------*/

/// Read by the tests.
volatile uint32_t g_diag_finished = 0;

/*----- Static function prototypes -----------------------------------*/

static void _encoder_callback(uint8_t index, uint8_t value);
static void _button_callback(uint8_t index, bool state);

/*----- Extern function implementations ------------------------------*/

t_status app_init(void) {

    report_init();
    measure_init();

    ft_register_panel_callback(ENCODER_EVENT, _encoder_callback);
    ft_register_panel_callback(BUTTON_EVENT, _button_callback);

    ft_start_delay(&g_pause, PAUSE_US);

    return SUCCESS;
}

void app_run(void) {

    // Only between measures, so that no file is left half written.
    if (!per_gpio_get_indexed(GPIO_POWER_BUTTON)) {
        ft_shutdown();
    }

    report_draw();

    if (g_finished) {

        measure_watch();

        if (g_save) {
            g_save = false;
            report("Save %s", report_save() == SUCCESS ? "ok" : "failed");
        }
        return;
    }

    if (!ft_delay(&g_pause)) {
        return;
    }

    if (!measure_next()) {

        report("Errors: %lu", report_errors());
        report("Save %s", report_save() == SUCCESS ? "ok" : "failed");
        report("End of report");

        g_finished = true;
        g_diag_finished = 1;
    }

    ft_start_delay(&g_pause, PAUSE_US);
}

/*----- Static function implementations ------------------------------*/

static void _encoder_callback(uint8_t index, uint8_t value) {

    report_scroll((int8_t)value > 0 ? 1 : -1);
}

static void _button_callback(uint8_t index, bool state) {

    if (state) {
        g_save = true;
    }
}

/*----- End of file --------------------------------------------------*/
