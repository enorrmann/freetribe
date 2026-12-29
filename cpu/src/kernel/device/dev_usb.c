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
 * @file    dev_usb.c
 *
 * @brief   What all USB devices have in common: identify and configure.
 *
 * Requests with data from the host are not supported, none is needed yet.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ft_arm.h"

#include "per_usb.h"

#include "dev_usb.h"

/*----- Macros -------------------------------------------------------*/

// bmRequestType
#define TYPE_IN 0x80
#define TYPE_KIND 0x60 // 0 is standard.
#define TO_DEVICE 0
#define TO_INTERFACE 1
#define TO_ENDPOINT 2

#define GET_STATUS 0
#define CLEAR_FEATURE 1
#define SET_ADDRESS 5
#define GET_DESCRIPTOR 6
#define GET_CONFIGURATION 8
#define SET_CONFIGURATION 9
#define GET_INTERFACE 10
#define SET_INTERFACE 11

#define FEATURE_HALT 0

#define DESCRIPTOR_DEVICE 1
#define DESCRIPTOR_CONFIGURATION 2
#define DESCRIPTOR_STRING 3

#define LANGUAGE_ENGLISH 0x0409

#define STATUS_SELF_POWERED 1

#define MIN(a, b) ((a) < (b) ? (a) : (b))

/*----- Typedefs -----------------------------------------------------*/

typedef struct {
    uint8_t type;
    uint8_t request;
    uint16_t value;
    uint16_t index;
    uint16_t length;
} t_usb_setup;

typedef char t_usb_setup_size[sizeof(t_usb_setup) == 8 ? 1 : -1];

/*----- Static variable definitions ----------------------------------*/

static const t_usb_device *g_device = NULL;

static volatile bool g_configured = false;
static uint8_t g_settings[USB_INTERFACES_MAX];

// Address is used when the request that sets it has ended.
static uint8_t g_address = 0;

// What is being sent.
static const uint8_t *g_data;
static uint32_t g_left;
static bool g_sending = false;
static bool g_short; // Less than what the host asked for.

// Answers which are made when asked.
static union {
    uint16_t half[1 + USB_STRING_MAX];
    uint8_t byte[2 * (1 + USB_STRING_MAX)];
} g_answer __attribute__((aligned(4)));

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static void _reset(void);
static void _suspend(bool suspended);
static void _control(void);
static void _frame(void);

static void _configure(bool on);
static void _setup(void);
static bool _request(const t_usb_setup *setup, uint32_t *length);
static bool _descriptor(uint16_t value, uint32_t *length);
static void _send(void);

static const t_usb_events g_events = {
    .reset = _reset,
    .suspend = _suspend,
    .control = _control,
    .frame = _frame,
};

/*----- Extern function implementations ------------------------------*/

t_status dev_usb_start(const t_usb_device *device) {

    dev_usb_stop();

    g_device = device;

    if (per_usb_init(&g_events) != SUCCESS) {
        g_device = NULL;
        return ERROR;
    }

    uint32_t state = arm_irq_save();
    per_usb_connect(true);
    arm_irq_restore(state);

    return SUCCESS;
}

void dev_usb_stop(void) {

    if (g_device == NULL) {
        return;
    }

    uint32_t state = arm_irq_save();

    per_usb_connect(false);
    _reset();

    arm_irq_restore(state);
}

bool dev_usb_configured(void) { return g_configured; }

/*----- Static function implementations ------------------------------*/

static void _reset(void) {

    _configure(false);

    g_address = 0;
    g_sending = false;

    per_usb_address(0);

    g_device->suspend(false);
}

static void _suspend(bool suspended) { g_device->suspend(suspended); }

static void _frame(void) { g_device->frame(); }

static void _configure(bool on) {

    for (uint32_t i = 0; i < USB_INTERFACES_MAX; i++) {
        g_settings[i] = 0;
    }

    per_usb_close_all();
    g_configured = on;
    g_device->configure(on);
}

/// Figure 25-6 of the reference manual.
static void _control(void) {

    uint16_t status = per_usb_control_status();

    if (status & USB_CONTROL_STALLED) {
        per_usb_control_set(0);
        g_sending = false;
    }

    if (status & USB_CONTROL_ABORTED) {
        // Host did not wait for the end.
        per_usb_control_set(USB_CONTROL_ABORT_SEEN);
        g_sending = false;
        g_address = 0;
    }

    if (g_address) {
        per_usb_address(g_address);
        g_address = 0;
    }

    if (status & USB_CONTROL_RECEIVED) {
        g_sending = false;
        _setup();

    } else if (g_sending && !(status & USB_CONTROL_SEND)) {
        _send();
    }
}

static void _setup(void) {

    // Aligned for reading by words.
    union {
        t_usb_setup setup;
        uint32_t word[2];
    } packet;

    uint32_t length = 0;

    if (per_usb_control_count() != sizeof(packet)) {
        per_usb_control_set(USB_CONTROL_TAKEN);
        return;
    }

    per_usb_fifo_read(0, &packet, sizeof(packet));

    if (!_request(&packet.setup, &length)) {
        per_usb_control_set(USB_CONTROL_TAKEN | USB_CONTROL_STALL);
        return;
    }

    if (!(packet.setup.type & TYPE_IN) || packet.setup.length == 0) {
        per_usb_control_set(USB_CONTROL_TAKEN | USB_CONTROL_END);
        return;
    }

    per_usb_control_set(USB_CONTROL_TAKEN);

    g_left = MIN(length, packet.setup.length);
    g_short = g_left < packet.setup.length;
    g_sending = true;

    _send();
}

/// Next packet. Host knows that it is the last one if it is not full, or if it
/// has everything it asked for.
static void _send(void) {

    uint32_t length = MIN(g_left, USB_CONTROL_SIZE);

    per_usb_fifo_write(0, g_data, length);

    g_data += length;
    g_left -= length;

    if (length < USB_CONTROL_SIZE || (g_left == 0 && !g_short)) {
        g_sending = false;
        per_usb_control_set(USB_CONTROL_SEND | USB_CONTROL_END);
    } else {
        per_usb_control_set(USB_CONTROL_SEND);
    }
}

/// Returns false if it is not supported. Data to send is left in `g_data`.
static bool _request(const t_usb_setup *setup, uint32_t *length) {

    uint8_t target = setup->type & 0x1f;
    uint8_t interface = setup->index;

    g_data = g_answer.byte;

    if (setup->type & TYPE_KIND ||
        (!(setup->type & TYPE_IN) && setup->length != 0) ||
        (target == TO_INTERFACE &&
         (!g_configured || interface >= g_device->interfaces))) {
        return false;
    }

    switch (setup->type << 8 | setup->request) {

    case (TYPE_IN | TO_DEVICE) << 8 | GET_STATUS:
        g_answer.half[0] = STATUS_SELF_POWERED;
        *length = 2;
        return true;

    case (TYPE_IN | TO_INTERFACE) << 8 | GET_STATUS:
    case (TYPE_IN | TO_ENDPOINT) << 8 | GET_STATUS:
        g_answer.half[0] = 0;
        *length = 2;
        return true;

    case TO_ENDPOINT << 8 | CLEAR_FEATURE:
        return setup->value == FEATURE_HALT; // They are never halted.

    case TO_DEVICE << 8 | SET_ADDRESS:
        g_address = setup->value & 0x7f;
        return true;

    case (TYPE_IN | TO_DEVICE) << 8 | GET_DESCRIPTOR:
        return _descriptor(setup->value, length);

    case (TYPE_IN | TO_DEVICE) << 8 | GET_CONFIGURATION:
        g_answer.byte[0] = g_configured;
        *length = 1;
        return true;

    case TO_DEVICE << 8 | SET_CONFIGURATION:
        if (setup->value > 1) {
            return false;
        }
        _configure(setup->value == 1);
        return true;

    case (TYPE_IN | TO_INTERFACE) << 8 | GET_INTERFACE:
        g_answer.byte[0] = g_settings[interface];
        *length = 1;
        return true;

    case TO_INTERFACE << 8 | SET_INTERFACE:
        if (!g_device->set_interface(interface, setup->value)) {
            return false;
        }
        g_settings[interface] = setup->value;
        return true;

    default:
        return false;
    }
}

static bool _descriptor(uint16_t value, uint32_t *length) {

    uint8_t index = value;

    switch (value >> 8) {

    case DESCRIPTOR_DEVICE:
        g_data = g_device->device;
        *length = g_data[0];
        return true;

    case DESCRIPTOR_CONFIGURATION:
        g_data = g_device->configuration;
        *length = g_data[2] | g_data[3] << 8;
        return index == 0;

    case DESCRIPTOR_STRING:

        *length = 2;

        if (index == 0) {
            g_answer.half[1] = LANGUAGE_ENGLISH;
            *length += 2;

        } else if (index <= g_device->string_count) {

            const char *text = g_device->strings[index - 1];

            for (uint32_t i = 1; *text && i <= USB_STRING_MAX; i++) {
                g_answer.half[i] = *text++;
                *length += 2;
            }

        } else {
            return false;
        }

        g_answer.half[0] = DESCRIPTOR_STRING << 8 | *length;
        return true;

    default:
        // Also for other speeds, which we do not have.
        return false;
    }
}

/*----- End of file --------------------------------------------------*/
