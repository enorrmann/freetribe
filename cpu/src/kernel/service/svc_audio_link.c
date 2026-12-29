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
 * @file    svc_audio_link.c
 *
 * @brief   Audio exchange with DSP through its Host DMA Port.
 *
 * Must be used from a single task.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_audio_link.h"

#include "knl_sched.h"

#include "svc_audio_link.h"
#include "svc_dsp.h"
#include "svc_ipc.h"

/*----- Macros -------------------------------------------------------*/

#define FRAME_SIZE (AUDIO_LINK_CHANNELS * sizeof(int32_t))
#define RING_MASK (AUDIO_LINK_FRAMES - 1)

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

static t_audio_link_status g_status;
static t_audio_link_control g_control;

// Frames taken from capture ring.
static uint16_t g_capture_read;

static uint32_t g_lost = 0;

// False until something is queued after the last stop.
static bool g_play_synced = false;

// Playback and capture can be used from different tasks.
static t_knl_lock g_lock;

static uint16_t g_claimed = 0;

static bool g_asked = false;
static bool g_open = false;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static t_status _open(void);
static t_status _enable(uint16_t flags);
static uint32_t _play(const int32_t *frames, uint32_t count);
static uint32_t _capture(int32_t *frames, uint32_t count);
static t_status _write_control(void);
static uint32_t _whole_bursts(uint32_t count, uint32_t limit);

/*----- Extern function implementations ------------------------------*/

t_status svc_audio_link_open(void) {

    knl_lock(&g_lock);
    t_status status = _open();
    knl_unlock(&g_lock);

    return status;
}

t_status svc_audio_link_update(void) {

    knl_lock(&g_lock);
    t_status status =
        svc_ipc_read(svc_dsp_audio_link(), &g_status, sizeof(g_status));
    knl_unlock(&g_lock);

    return status;
}

t_status svc_audio_link_claim(uint16_t flag) {

    knl_lock(&g_lock);

    bool available = !(g_claimed & flag);
    g_claimed |= flag;

    knl_unlock(&g_lock);

    return available ? SUCCESS : ERROR;
}

t_status svc_audio_link_start(uint16_t flag) {

    knl_lock(&g_lock);
    t_status status = _enable(g_control.flags | flag);
    knl_unlock(&g_lock);

    return status;
}

void svc_audio_link_release(uint16_t flag) {

    knl_lock(&g_lock);

    if (g_control.flags & flag) {
        _enable(g_control.flags & ~flag);
    }
    g_claimed &= ~flag;

    knl_unlock(&g_lock);
}

uint32_t svc_audio_link_play_level(void) {

    if (!g_play_synced) {
        return 0;
    }

    return (uint16_t)(g_control.play_write - g_status.play_read);
}

uint32_t svc_audio_link_play(const int32_t *frames, uint32_t count) {

    knl_lock(&g_lock);
    uint32_t done = _play(frames, count);
    knl_unlock(&g_lock);

    return done;
}

uint32_t svc_audio_link_capture(int32_t *frames, uint32_t count) {

    knl_lock(&g_lock);
    uint32_t done = _capture(frames, count);
    knl_unlock(&g_lock);

    return done;
}

uint32_t svc_audio_link_lost(void) { return g_lost; }

uint16_t svc_audio_link_underruns(void) { return g_status.underruns; }

/*----- Static function implementations ------------------------------*/

static t_status _open(void) {

    if (g_open) {
        return SUCCESS;
    }

    if (svc_dsp_audio_link() == 0) {

        if (!g_asked) {
            g_asked = true;
            svc_ipc_open();
            svc_dsp_get_audio_link();
        }
        return WARNING;
    }

    if (svc_ipc_open() != SUCCESS || svc_audio_link_update() != SUCCESS) {
        return ERROR;
    }

    if (g_status.magic != AUDIO_LINK_MAGIC ||
        g_status.version != AUDIO_LINK_VERSION ||
        g_status.frames != AUDIO_LINK_FRAMES) {

        return ERROR;
    }

    g_open = true;

    return _enable(0);
}

static t_status _enable(uint16_t flags) {

    uint16_t started = flags & ~g_control.flags;

    if (!g_open) {
        return ERROR;
    }

    if (started && svc_audio_link_update() != SUCCESS) {
        return ERROR;
    }

    if (!(flags & AUDIO_LINK_PLAY)) {
        // Whatever is left in the ring will be old next time.
        g_play_synced = false;
    }

    if (started & AUDIO_LINK_CAPTURE) {
        g_capture_read = g_status.capture_write;
    }

    g_control.flags = flags;

    return _write_control();
}

static uint32_t _play(const int32_t *frames, uint32_t count) {

    uint32_t level = svc_audio_link_play_level();

    if (!g_play_synced || level > AUDIO_LINK_FRAMES) {
        // Start from where the DSP is.
        g_control.play_write = g_status.play_read;
        g_play_synced = true;
        level = 0;
    }

    uint32_t total = _whole_bursts(count, AUDIO_LINK_FRAMES - level);

    for (uint32_t done = 0; done < total;) {

        uint32_t index = (g_control.play_write + done) & RING_MASK;
        uint32_t length = AUDIO_LINK_FRAMES - index;

        if (length > total - done) {
            length = total - done;
        }

        if (svc_ipc_write(g_status.play_address + index * FRAME_SIZE,
                          frames + done * AUDIO_LINK_CHANNELS,
                          length * FRAME_SIZE) != SUCCESS) {
            return 0;
        }

        done += length;
    }

    if (total) {
        // Counter goes after data, DSP reads as soon as it changes.
        g_control.play_write += total;

        if (_write_control() != SUCCESS) {
            g_control.play_write -= total;
            return 0;
        }
    }

    return total;
}

static uint32_t _capture(int32_t *frames, uint32_t count) {

    uint16_t level = g_status.capture_write - g_capture_read;

    // Leave room for blocks which the DSP writes while we read.
    if (level > AUDIO_LINK_FRAMES * 3 / 4) {
        // We were late. Skip to the most recent half.
        g_lost += level - AUDIO_LINK_FRAMES / 2;
        g_capture_read = g_status.capture_write - AUDIO_LINK_FRAMES / 2;
        level = AUDIO_LINK_FRAMES / 2;
    }

    uint32_t total = _whole_bursts(count, level);

    for (uint32_t done = 0; done < total;) {

        uint32_t index = g_capture_read & RING_MASK;
        uint32_t length = AUDIO_LINK_FRAMES - index;

        if (length > total - done) {
            length = total - done;
        }

        if (svc_ipc_read(g_status.capture_address + index * FRAME_SIZE,
                         frames + done * AUDIO_LINK_CHANNELS,
                         length * FRAME_SIZE) != SUCCESS) {
            return done;
        }

        g_capture_read += length;
        done += length;
    }

    return total;
}

static t_status _write_control(void) {

    return svc_ipc_write(g_status.control_address, &g_control,
                         sizeof(g_control));
}

static uint32_t _whole_bursts(uint32_t count, uint32_t limit) {

    if (count > limit) {
        count = limit;
    }

    return count - count % AUDIO_LINK_BURST_FRAMES;
}

/*----- End of file --------------------------------------------------*/
