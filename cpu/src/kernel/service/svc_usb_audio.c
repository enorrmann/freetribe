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
 * @file    svc_usb_audio.c
 *
 * @brief   Sound card for a computer.
 *
 * Interrupt of each frame of USB (1 ms) moves packets between the controller
 * and a ring for each direction. Background moves them between the rings and
 * the DSP. For each ring, one side only writes and the other only reads.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "per_usb.h"

#include "dev_usb.h"

#include "svc_audio_link.h"
#include "svc_background.h"
#include "svc_delay.h"
#include "svc_usb_audio.h"

/*----- Macros -------------------------------------------------------*/

// Windows keeps descriptors for each combination of the three.
/// TODO: Get our own from pid.codes.
#define VENDOR_ID 0x1c1c
#define PRODUCT_ID 0x0010
#define DEVICE_VERSION 0x0200

#define CHANNELS 2
#define FRAME_SIZE (CHANNELS * 3)

// Frames in each packet, one more or less follows the clock of the codec.
#define PACKET_FRAMES 48
#define PACKET_SIZE ((PACKET_FRAMES + 1) * FRAME_SIZE)

#define FEEDBACK_SIZE 3

#define PLAY_ENDPOINT 1
#define FEEDBACK_ENDPOINT (1 | USB_IN)
#define RECORD_ENDPOINT (2 | USB_IN)

#define PLAY_INTERFACE 1
#define RECORD_INTERFACE 2

// A power of 2, and 21 ms.
#define RING_FRAMES 1024
#define RING_MASK (RING_FRAMES - 1)

// Of the DSP.
#define DSP_BLOCK_FRAMES 16

// If there is this much above what is wanted, host ignores our clock.
#define EXCESS_FRAMES 256

// Changes of level are averaged for 64 ms.
#define FILTER_SHIFT 6

#define PERIOD_US 1500
#define PERIOD_SHORT_US 500

#define MIN(a, b) ((a) < (b) ? (a) : (b))

// Bytes of descriptors.
#define U16(x) ((x) & 0xff), ((x) >> 8)
#define U24(x) ((x) & 0xff), (((x) >> 8) & 0xff), ((x) >> 16)

#define CONFIGURATION_LENGTH 183
#define CONTROL_LENGTH 52

#define ISO_ASYNC 0x05
#define ISO_FEEDBACK 0x11

/*----- Typedefs -----------------------------------------------------*/

typedef struct {
    int32_t frames[RING_FRAMES][CHANNELS];

    // Frames since the start. Difference is what the ring has.
    volatile uint32_t write;
    volatile uint32_t read;

    volatile bool open;    ///< Host uses it.
    volatile bool running; ///< False while waiting for enough frames.
    bool claimed;          ///< Direction of the audio link is ours.

    volatile uint32_t level; ///< Between host and DSP.
    volatile uint32_t gaps;
    int32_t average; ///< Of level, with 8 fractional bits.
} t_usb_stream;

/*----- Static function prototypes -----------------------------------*/

static void _configure(bool on);
static bool _set_interface(uint8_t interface, uint8_t setting);
static void _suspend(bool suspended);
static void _record_forget(void);
static void _frame(void);

static void _unpack(uint32_t length);
static void _send_feedback(void);
static void _send_packet(void);
static void _pack(uint32_t count);
static int32_t _correction(t_usb_stream *stream, uint32_t level);

static void _task(void);
static void _play_task(bool open);
static void _play_begin(void);
static void _play_skip(uint32_t count);
static void _play_move(void);
static void _record_task(bool open);
static void _release(t_usb_stream *stream, uint16_t flag);

/*----- Static variable definitions ----------------------------------*/

static const uint8_t g_device_descriptor[18] __attribute__((aligned(4))) = {
    18, 0x01,            // Device.
    U16(0x0200),         // Version of USB.
    0, 0, 0,             // Class is in each interface.
    USB_CONTROL_SIZE,    //
    U16(VENDOR_ID),      //
    U16(PRODUCT_ID),     //
    U16(DEVICE_VERSION), //
    1, 2, 0,             // Strings: manufacturer, product and serial number.
    1,                   // Configurations.
};

static const uint8_t g_configuration[] __attribute__((aligned(4))) = {
    9, 0x02, U16(CONFIGURATION_LENGTH), 3, 1, 0,
    0xc0, // Self powered.
    0,    // Takes nothing from the bus.

    // Audio control. Without controls, computer uses its own volume.
    9, 0x04, 0, 0, 0, 0x01, 0x01, 0, 0,
    10, 0x24, 0x01, U16(0x0100), U16(CONTROL_LENGTH), 2, PLAY_INTERFACE,
    RECORD_INTERFACE,
    12, 0x24, 0x02, 1, U16(0x0101), 0, CHANNELS, U16(0x0003), 0, 0, // From USB
    9, 0x24, 0x03, 2, U16(0x0301), 0, 1, 0,                         // to output
    12, 0x24, 0x02, 3, U16(0x0603), 0, CHANNELS, U16(0x0003), 0, 0, // Input
    9, 0x24, 0x03, 4, U16(0x0101), 0, 3, 0,                         // to USB

    // Playback, without and with audio.
    9, 0x04, PLAY_INTERFACE, 0, 0, 0x01, 0x02, 0, 0,
    9, 0x04, PLAY_INTERFACE, 1, 2, 0x01, 0x02, 0, 0,
    7, 0x24, 0x01, 1, 1, U16(0x0001),
    11, 0x24, 0x02, 0x01, CHANNELS, 3, 24, 1, U24(48000),
    9, 0x05, PLAY_ENDPOINT, ISO_ASYNC, U16(PACKET_SIZE), 1, 0,
    FEEDBACK_ENDPOINT,
    7, 0x25, 0x01, 0, 0, U16(0),
    9, 0x05, FEEDBACK_ENDPOINT, ISO_FEEDBACK, U16(FEEDBACK_SIZE), 1, 3, 0,

    // Recording, without and with audio.
    9, 0x04, RECORD_INTERFACE, 0, 0, 0x01, 0x02, 0, 0,
    9, 0x04, RECORD_INTERFACE, 1, 1, 0x01, 0x02, 0, 0,
    7, 0x24, 0x01, 4, 1, U16(0x0001),
    11, 0x24, 0x02, 0x01, CHANNELS, 3, 24, 1, U24(48000),
    9, 0x05, RECORD_ENDPOINT, ISO_ASYNC, U16(PACKET_SIZE), 1, 0, 0,
    7, 0x25, 0x01, 0, 0, U16(0),
};

typedef char t_configuration_check
    [sizeof(g_configuration) == CONFIGURATION_LENGTH ? 1 : -1];

static const char *const g_strings[] = {"Freetribe", "Freetribe Audio"};

static const t_usb_device g_device = {
    .device = g_device_descriptor,
    .configuration = g_configuration,
    .strings = g_strings,
    .string_count = sizeof(g_strings) / sizeof(g_strings[0]),
    .interfaces = 3,
    .configure = _configure,
    .set_interface = _set_interface,
    .suspend = _suspend,
    .frame = _frame,
};

static t_usb_stream g_play;
static t_usb_stream g_record;

static volatile bool g_suspended = false;

// Wanted level of both.
static volatile uint32_t g_latency = USB_AUDIO_LATENCY_DEFAULT;

// Fraction of a frame which has not been sent, of 65536.
static uint32_t g_fraction;

static t_delay_state g_period;
static uint16_t g_underruns;

// Only for the interrupt. Complete words, to work with 2 frames in 3 words.
static uint32_t g_packet[PACKET_SIZE / 4 + 3];

/*----- Extern variable definitions ----------------------------------*/

/*----- Extern function implementations ------------------------------*/

t_status svc_usb_audio_start(uint32_t latency) {

    if (latency < USB_AUDIO_LATENCY_MIN || latency > USB_AUDIO_LATENCY_MAX) {
        return ERROR;
    }

    dev_usb_stop();

    g_latency = latency - latency % AUDIO_LINK_BURST_FRAMES;
    delay_start(&g_period, PERIOD_SHORT_US);

    if (svc_background_add(_task) != SUCCESS) {
        return ERROR;
    }

    return dev_usb_start(&g_device);
}

void svc_usb_audio_stop(void) { dev_usb_stop(); }

void svc_usb_audio_status(t_usb_audio_status *status) {

    status->connected = dev_usb_configured() && !g_suspended;
    status->playing = g_play.open && g_play.running;
    status->recording = g_record.open && g_record.running;
    status->play_level = g_play.level;
    status->record_level = g_record.level;
    status->play_gaps = g_play.gaps;
    status->record_gaps = g_record.gaps;
    status->errors = per_usb_errors();
}

/*----- Static function implementations ------------------------------*/

// Called from the interrupt.

static void _configure(bool on) {

    g_play.open = false;
    g_record.open = false;
    _record_forget();

    per_usb_frames(false);

    if (on) {
        // Always fit, sizes are fixed.
        per_usb_open(PLAY_ENDPOINT, PACKET_SIZE, 2);
        per_usb_open(FEEDBACK_ENDPOINT, FEEDBACK_SIZE, 1);
        per_usb_open(RECORD_ENDPOINT, PACKET_SIZE, 2);
    }
}

static bool _set_interface(uint8_t interface, uint8_t setting) {

    bool open = setting == 1;

    if (setting > (interface == 0 ? 0 : 1)) {
        return false;
    }

    if (interface == PLAY_INTERFACE) {
        per_usb_flush(PLAY_ENDPOINT);
        per_usb_flush(FEEDBACK_ENDPOINT);
        g_play.open = open;

    } else if (interface == RECORD_INTERFACE) {
        per_usb_flush(RECORD_ENDPOINT);
        _record_forget();
        g_record.open = open;
    }

    per_usb_frames(g_play.open || g_record.open);

    return true;
}

static void _suspend(bool suspended) {

    _record_forget();
    g_suspended = suspended;
}

/// Wait again for enough frames, those of the ring are old.
static void _record_forget(void) {

    g_record.running = false;
    g_record.read = g_record.write;
    g_fraction = 0;
}

static void _frame(void) {

    uint32_t length;

    if (g_play.open) {

        // One, or two if the previous interrupt was late.
        for (uint32_t i = 0; i < 2; i++) {
            if (per_usb_receive(PLAY_ENDPOINT, g_packet, &length)) {
                _unpack(length);
            }
        }
        _send_feedback();
    }

    if (g_record.open) {
        for (uint32_t i = 0; i < 2 && per_usb_ready(RECORD_ENDPOINT); i++) {
            _send_packet();
        }
    }
}

/// From packet to ring.
static void _unpack(uint32_t length) {

    uint32_t count = length / FRAME_SIZE;
    uint32_t write = g_play.write;

    const uint32_t *in = g_packet;

    if (count > RING_FRAMES - (write - g_play.read)) {
        // Background has not run for a long time, it will count the gap.
        return;
    }

    for (uint32_t i = 0; i < count; i += 2, in += 3) {

        int32_t *out = g_play.frames[(write + i) & RING_MASK];

        out[0] = in[0] << 8;
        out[1] = (in[0] >> 24) << 8 | in[1] << 16;

        if (i + 1 < count) {
            out = g_play.frames[(write + i + 1) & RING_MASK];

            out[0] = (in[1] >> 16) << 8 | in[2] << 24;
            out[1] = in[2] & 0xffffff00;
        }
    }

    g_play.write = write + count;
}

/// Tell the host how many frames we need each ms, with 14 fractional bits.
static void _send_feedback(void) {

    if (!g_play.running) {
        g_play.average = g_latency << 8;
        g_play.level = g_latency;
    }

    int32_t correction = _correction(&g_play, g_play.level);
    uint32_t rate = ((PACKET_FRAMES << 16) - correction) >> 2;

    if (per_usb_ready(FEEDBACK_ENDPOINT)) {
        per_usb_send(FEEDBACK_ENDPOINT, &rate, FEEDBACK_SIZE);
    }
}

static void _send_packet(void) {

    uint32_t level = g_record.write - g_record.read;
    uint32_t count = PACKET_FRAMES;

    if (!g_record.running && level >= g_latency) {
        g_record.running = true;
        g_record.average = g_latency << 8;
    }

    if (g_record.running && level > g_latency + EXCESS_FRAMES) {
        // Host has not been reading, continue with what is recent.
        g_record.read = g_record.write - g_latency;
        g_record.gaps++;
        level = g_latency;
    }

    if (g_record.running) {

        g_fraction += (PACKET_FRAMES << 16) + _correction(&g_record, level);
        count = g_fraction >> 16;
        g_fraction &= 0xffff;

        if (level < count) {
            g_record.running = false;
            g_record.gaps++;
        }
    }

    if (g_record.running) {
        _pack(count);
        g_record.read += count;

    } else {
        count = PACKET_FRAMES;

        for (uint32_t i = 0; i < sizeof(g_packet) / sizeof(g_packet[0]); i++) {
            g_packet[i] = 0;
        }
    }

    per_usb_send(RECORD_ENDPOINT, g_packet, count * FRAME_SIZE);
}

/// From ring to packet.
static void _pack(uint32_t count) {

    uint32_t read = g_record.read;
    uint32_t *out = g_packet;

    for (uint32_t i = 0; i < count; i += 2, out += 3) {

        // Second one can be old if count is odd, but then it is not sent.
        const int32_t *a = g_record.frames[(read + i) & RING_MASK];
        const int32_t *b = g_record.frames[(read + i + 1) & RING_MASK];

        out[0] = (uint32_t)a[0] >> 8 | (a[1] & 0xff00) << 16;
        out[1] = (uint32_t)a[1] >> 16 | (b[0] & 0x00ffff00) << 8;
        out[2] = (uint32_t)b[0] >> 24 | (b[1] & 0xffffff00);
    }
}

/// Frames per ms, of 65536, which take the level to what is wanted in about
/// 256 ms. At most half a frame, clocks differ in much less.
static int32_t _correction(t_usb_stream *stream, uint32_t level) {

    int32_t change = (int32_t)(level << 8) - stream->average;
    stream->average += change >> FILTER_SHIFT;

    int32_t correction = stream->average - (int32_t)(g_latency << 8);

    if (correction > 0x8000) {
        return 0x8000;
    }
    if (correction < -0x8000) {
        return -0x8000;
    }

    return correction;
}

// Called from the background.

static void _task(void) {

    bool play = g_play.open && !g_suspended;
    bool record = g_record.open && !g_suspended;

    if (!play && !record && !g_play.claimed && !g_record.claimed) {
        return;
    }

    if (!delay_us(&g_period)) {
        return;
    }
    delay_start(&g_period, g_latency < USB_AUDIO_LATENCY_DEFAULT
                               ? PERIOD_SHORT_US
                               : PERIOD_US);

    _play_task(play);
    _record_task(record);
}

static void _play_task(bool open) {

    if (!g_play.claimed) {

        // Nobody plays it.
        _play_skip(g_play.write - g_play.read);

        if (open && svc_audio_link_claim(AUDIO_LINK_PLAY) == SUCCESS) {
            g_play.claimed = true;
        }
        return;
    }

    if (!g_play.running) {

        if (open) {
            _play_begin();
        } else {
            _release(&g_play, AUDIO_LINK_PLAY);
        }
        return;
    }

    if (svc_audio_link_update() != SUCCESS) {
        _release(&g_play, AUDIO_LINK_PLAY);
        return;
    }

    uint32_t waiting = g_play.write - g_play.read;
    uint32_t level = waiting + svc_audio_link_play_level();
    uint16_t underruns = svc_audio_link_underruns();

    g_play.level = level;

    // We were late, or host ignores what we ask.
    bool gap =
        underruns != g_underruns || level > g_latency + EXCESS_FRAMES;

    if (gap && level > g_latency) {
        _play_skip(MIN(level - g_latency, waiting));
    }
    g_underruns = underruns;

    _play_move();

    bool ended = svc_audio_link_play_level() < DSP_BLOCK_FRAMES;

    if (ended) {
        // Host has stopped sending. Leave the DSP for others until it returns.
        _release(&g_play, AUDIO_LINK_PLAY);
    }

    if (open && (gap || ended)) {
        g_play.gaps++;
    }
}

/// Start when there is enough.
static void _play_begin(void) {

    uint32_t waiting = g_play.write - g_play.read;

    if (svc_audio_link_open() != SUCCESS) {
        _play_skip(waiting);
        return;
    }

    if (waiting < g_latency) {
        return;
    }

    _play_skip(waiting - g_latency);

    if (svc_audio_link_update() != SUCCESS) {
        return;
    }

    g_underruns = svc_audio_link_underruns();
    g_play.level = g_latency;
    _play_move();

    if (svc_audio_link_start(AUDIO_LINK_PLAY) == SUCCESS) {
        g_play.running = true;
    }
}

/// Whole bursts, so the end of the ring is never in the middle of one.
static void _play_skip(uint32_t count) {

    g_play.read += count - count % AUDIO_LINK_BURST_FRAMES;
}

/// From ring to DSP. What is above the latency stays here, where it can still
/// be skipped.
static void _play_move(void) {

    uint32_t limit = g_latency + PACKET_FRAMES;
    uint32_t done;

    do {
        uint32_t level = svc_audio_link_play_level();
        uint32_t read = g_play.read;
        uint32_t index = read & RING_MASK;
        uint32_t count = MIN(g_play.write - read, RING_FRAMES - index);

        count = MIN(count, level < limit ? limit - level : 0);

        done = svc_audio_link_play(g_play.frames[index], count);
        g_play.read = read + done;

    } while (done);
}

static void _record_task(bool open) {

    static bool started = false;

    uint32_t done;

    if (!open) {
        if (g_record.claimed) {
            _release(&g_record, AUDIO_LINK_CAPTURE);
        }
        started = false;
        return;
    }

    if (!g_record.claimed) {
        if (svc_audio_link_claim(AUDIO_LINK_CAPTURE) != SUCCESS) {
            return;
        }
        g_record.claimed = true;
        started = false;
    }

    if (!started) {
        started = svc_audio_link_open() == SUCCESS &&
                  svc_audio_link_start(AUDIO_LINK_CAPTURE) == SUCCESS;
        return;
    }

    if (svc_audio_link_update() != SUCCESS) {
        _release(&g_record, AUDIO_LINK_CAPTURE);
        return;
    }

    do {
        uint32_t write = g_record.write;
        uint32_t index = write & RING_MASK;
        uint32_t room = RING_FRAMES - (write - g_record.read);

        done = svc_audio_link_capture(g_record.frames[index],
                                      MIN(room, RING_FRAMES - index));
        g_record.write = write + done;

    } while (done);

    g_record.level = g_record.write - g_record.read;
}

static void _release(t_usb_stream *stream, uint16_t flag) {

    svc_audio_link_release(flag);

    stream->claimed = false;

    if (stream == &g_play) {
        stream->running = false;
    }
}

/*----- End of file --------------------------------------------------*/
