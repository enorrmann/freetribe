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
 * @file    svc_panel.c
 *
 * @brief   Interface to panel controls and LED.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "dev_mcu.h"

#include "svc_delay.h"
#include "svc_event.h"
#include "svc_panel.h"
#include "svc_systick.h"

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

// Between greetings to the MCU, until it answers. An answer takes 1 ms.
#define GREETING_INTERVAL_US 20000

/*----- Typedefs -----------------------------------------------------*/

typedef enum {
    STATE_INIT,
    STATE_RUN,
    STATE_ERROR,
} t_panel_task_state;

typedef enum {
    MSG_ID_CONTROL = 0x05,
    MSG_ID_ACK = 0x80,
    MSG_ID_BUTTONS_LSW = 0x91, // Low word of 64 bit held buttons mask.
    MSG_ID_BUTTONS_MSW = 0x92  // High word.
} t_panel_msg_id;

typedef void (*t_button_callback)(uint8_t button, bool state);
typedef void (*t_encoder_callback)(uint8_t enc, int8_t val);
typedef void (*t_knob_callback)(uint8_t knob, uint8_t val);
typedef void (*t_undefined_callback)(void);
typedef void (*t_trigger_callback)(uint8_t pad, uint8_t vel, bool state);
typedef void (*t_xy_pad_callback)(uint32_t x_val, uint32_t y_val);
typedef void (*t_panel_ack_callback)(uint32_t version);
typedef void (*t_held_buttons_callback)(uint32_t *held_buttons);

/*----- Static variable definitions ----------------------------------*/

static uint8_t g_led_current_brightness[LED_COUNT] = {0};

static t_button_callback p_button_callback = NULL;
static t_encoder_callback p_encoder_callback = NULL;
static t_knob_callback p_knob_callback = NULL;
static t_undefined_callback p_undefined_callback = NULL;
static t_trigger_callback p_trigger_callback = NULL;
static t_xy_pad_callback p_xy_pad_callback = NULL;
static t_panel_ack_callback p_panel_ack_callback = NULL;
static t_held_buttons_callback p_held_buttons_callback = NULL;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static t_status _panel_init(void);
static t_status _panel_parse(uint8_t *msg);

static void _publish(e_event_id id, const void *data, uint8_t length);
static void _handle_trigger(const uint8_t *msg);

static void _led_listener(const t_event *event);
static void _trigger_mode_listener(const t_event *event);

/*----- Extern function implementations ------------------------------*/

void svc_panel_task(void) {

    static t_panel_task_state state = STATE_INIT;
    static uint8_t panel_msg[5] = {0};

    switch (state) {

    case STATE_INIT:
        if (error_check(_panel_init()) == SUCCESS) {
            state = STATE_RUN;
        }
        // Remain in INIT state until initialisation successful.
        break;

    case STATE_RUN:

        // Drain the queue, moving a knob sends bursts of messages.
        while (dev_mcu_rx_dequeue(panel_msg) == SUCCESS) {
            _publish(SVC_EVENT_MCU_DATA_RX, panel_msg, sizeof(panel_msg));
            _panel_parse(panel_msg);
        }

        dev_mcu_resync(systick_get());
        // No error if MCU message not available.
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

void svc_panel_register_callback(t_panel_event event, void *callback) {

    // Passing NULL clears the registration.
    switch (event) {

    case BUTTON_EVENT:
        p_button_callback = (t_button_callback)callback;
        break;

    case ENCODER_EVENT:
        p_encoder_callback = (t_encoder_callback)callback;
        break;

    case KNOB_EVENT:
        p_knob_callback = (t_knob_callback)callback;
        break;

    case UNDEFINED_EVENT:
        p_undefined_callback = (t_undefined_callback)callback;
        break;

    case TRIGGER_EVENT:
        p_trigger_callback = (t_trigger_callback)callback;
        break;

    case XY_PAD_EVENT:
        p_xy_pad_callback = (t_xy_pad_callback)callback;
        break;

    case PANEL_ACK_EVENT:
        p_panel_ack_callback = (t_panel_ack_callback)callback;
        break;

    case HELD_BUTTONS_EVENT:
        p_held_buttons_callback = (t_held_buttons_callback)callback;
        break;

    default:
        break;
    }
}

void svc_panel_request_buttons(void) {

    uint8_t msg[5] = {0};

    msg[0] = 0x91;

    dev_mcu_tx_enqueue(msg);
}

void svc_panel_calib_xy(uint32_t xcal, uint32_t ycal) {

    uint8_t msg[5];

    msg[0] = 0x85;
    msg[1] = (xcal >> 24) & 0xff;
    msg[2] = (xcal >> 16) & 0xff;
    msg[3] = (xcal >> 8) & 0xff;
    msg[4] = xcal & 0xff;

    dev_mcu_tx_enqueue(msg);

    msg[0] = 0x86;
    msg[1] = (ycal >> 24) & 0xff;
    msg[2] = (ycal >> 16) & 0xff;
    msg[3] = (ycal >> 8) & 0xff;
    msg[4] = ycal & 0xff;

    dev_mcu_tx_enqueue(msg);
}

void svc_panel_set_trigger_mode(uint8_t mode) {

    uint8_t msg[5] = {0};

    if (mode != 0) {
        mode = 1;
    }

    msg[0] = 0x84;
    msg[1] = mode;

    dev_mcu_tx_enqueue(msg);
}

/**
 * Set LED.
 */
void svc_panel_set_led(t_led_index led_index, uint8_t brightness) {

    uint8_t mcu_msg[5] = {0, 0, 0, 0, 0};

    if (led_index >= LED_COUNT) {
        return;
    }

    mcu_msg[1] = led_index;
    mcu_msg[2] = brightness;

    dev_mcu_tx_enqueue(mcu_msg);
    g_led_current_brightness[led_index] = brightness;
}

/**
 * Toggle LED.
 */
/// TODO: Toggle to specific brightness.
void svc_panel_toggle_led(t_led_index led_index) {

    if (led_index < LED_COUNT) {

        svc_panel_set_led(led_index,
                          g_led_current_brightness[led_index] ? 0x00 : 0xff);
    }
}

/*----- Static function implementations ------------------------------*/

static t_status _panel_init(void) {

    dev_mcu_init();

    t_status result = TASK_INIT_ERROR;

    uint8_t greeting[5] = {0x80};
    uint8_t panel_msg[5] = {0};
    t_delay_state interval;

    // Send initial message to MCU.
    dev_mcu_tx_enqueue(greeting);
    delay_start(&interval, GREETING_INTERVAL_US);

    // Block until MCU acknowledges.
    // System is not useful without MCU running.
    while (dev_mcu_rx_dequeue(panel_msg) != SUCCESS) {

        // Bytes can be lost in both directions. If it was only asked once, the
        // kernel would stay here forever.
        dev_mcu_resync(systick_get());

        if (delay_us(&interval)) {
            dev_mcu_tx_enqueue(greeting);
            delay_start(&interval, GREETING_INTERVAL_US);
        }
    }

    _panel_parse(panel_msg);

    svc_event_subscribe(SVC_EVENT_PANEL_LED, _led_listener);
    svc_event_subscribe(SVC_EVENT_PANEL_TRIGGER_MODE, _trigger_mode_listener);

    result = SUCCESS;

    return result;
}

// Only queue events which something is listening to.
static void _publish(e_event_id id, const void *data, uint8_t length) {

    if (svc_event_has_listener(id)) {

        t_event event = {.id = id, .len = length, .data = (uint8_t *)data};

        svc_event_publish(&event);
    }
}

static void _handle_trigger(const uint8_t *msg) {

    t_trigger trigger = {
        .index = msg[1], .value = msg[3], .state = (bool)msg[4]};

    if (p_trigger_callback != NULL) {
        (p_trigger_callback)(trigger.index, trigger.value, trigger.state);
    }

    _publish(SVC_EVENT_PANEL_TRIGGER, &trigger, sizeof(trigger));
}

// Lets interrupt handlers set an LED by publishing an event.
static void _led_listener(const t_event *event) {

    const t_led *led = (const t_led *)event->data;

    svc_panel_set_led(led->index, led->value);
}

static void _trigger_mode_listener(const t_event *event) {

    svc_panel_set_trigger_mode(event->data[0]);
}

static t_status _panel_parse(uint8_t *msg) {

    t_status result = PANEL_PARSE_ERROR;
    static uint32_t held_buttons[2];
    uint32_t version;

    t_button button;
    t_encoder encoder;
    t_knob knob;
    t_touchpad touch;

    switch (msg[0]) {

    case BUTTON_EVENT:
        if (p_button_callback != NULL) {
            (p_button_callback)(msg[1], (bool)msg[2]);
        }
        button = (t_button){.index = msg[1], .state = msg[2]};
        _publish(SVC_EVENT_PANEL_BUTTON, &button, sizeof(button));
        result = SUCCESS;
        break;

    case ENCODER_EVENT:
        if (p_encoder_callback != NULL) {
            (p_encoder_callback)(msg[1], (int8_t)(msg[3]));
        }
        encoder = (t_encoder){.index = msg[1], .value = (int8_t)msg[3]};
        _publish(SVC_EVENT_PANEL_ENCODER, &encoder, sizeof(encoder));
        result = SUCCESS;
        break;

    case KNOB_EVENT:
        // In continuous mode, trigger pads use KNOB_EVENT message ID.
        if (msg[1] >= 0x11) {
            _handle_trigger(msg);

        } else {
            if (p_knob_callback != NULL) {
                (p_knob_callback)(msg[1], msg[3]);
            }
            knob = (t_knob){.index = msg[1], .value = msg[3]};
            _publish(SVC_EVENT_PANEL_KNOB, &knob, sizeof(knob));
        }
        result = SUCCESS;
        break;

    case UNDEFINED_EVENT:
        if (p_undefined_callback != NULL) {
            (p_undefined_callback)();
        }
        result = SUCCESS;
        break;

    case TRIGGER_EVENT:
        _handle_trigger(msg);
        result = SUCCESS;
        break;

    case XY_PAD_EVENT:
        touch = (t_touchpad){.x = msg[1] << 8 | msg[2],
                             .y = msg[3] << 8 | msg[4]};

        if (p_xy_pad_callback != NULL) {
            (p_xy_pad_callback)(touch.x, touch.y);
        }
        _publish(SVC_EVENT_PANEL_TOUCHPAD, &touch, sizeof(touch));
        result = SUCCESS;
        break;

    case MSG_ID_ACK:
        /// TODO: Is this actually version number?
        version = msg[1] << 0x18 | msg[2] << 0x10 | msg[3] << 0x8 | msg[4];

        if (p_panel_ack_callback != NULL) {
            p_panel_ack_callback(version);
        }
        _publish(SVC_EVENT_PANEL_ACK, &version, sizeof(version));
        result = SUCCESS;
        break;

    case MSG_ID_BUTTONS_LSW:
        held_buttons[0] =
            msg[1] << 0x18 | msg[2] << 0x10 | msg[3] << 0x8 | msg[4];
        // Callback not triggered until MSW received.
        result = SUCCESS;
        break;

    case MSG_ID_BUTTONS_MSW:
        held_buttons[1] =
            msg[1] << 0x18 | msg[2] << 0x10 | msg[3] << 0x8 | msg[4];

        if (p_held_buttons_callback != NULL) {
            p_held_buttons_callback(held_buttons);
        }
        _publish(SVC_EVENT_PANEL_HELD_BUTTONS, held_buttons,
                 sizeof(held_buttons));

        /// TODO: Clear state?
        // held_buttons[0] = 0;
        // held_buttons[1] = 0;

        result = SUCCESS;
        break;

    default:
        /// TODO: Handle unknown msg_id.
        result = WARNING;
        break;
    }

    return result;
}

/*----- End of file --------------------------------------------------*/
