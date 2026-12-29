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
 * @file    svc_audio_file.c
 *
 * @brief   Play and record WAV files, between SD card and DSP.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ff.h"

#include "knl_sched.h"

#include "svc_audio_file.h"
#include "svc_audio_link.h"
#include "svc_background.h"
#include "svc_delay.h"
#include "svc_stream.h"

/*----- Macros -------------------------------------------------------*/

#define SAMPLE_RATE 48000
#define CHANNELS AUDIO_LINK_CHANNELS

// Cards can stop for some hundreds of milliseconds. This is 0.9 s at the
// highest rate that is recorded.
#define BUFFER_SIZE (256 * 1024)

// Frames moved in each step, and samples of their conversion.
#define STEP_FRAMES 128

// Rings of the DSP last 10.7 ms.
#define PERIOD_US 2000

// DSP takes this many at a time.
#define DSP_BLOCK_FRAMES 16

#define OPEN_TIMEOUT_US 1000000

#define WAV_PCM 1
#define WAV_EXTENSIBLE 0xfffe

#define FOURCC(a, b, c, d)                                                     \
    ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 |                \
     (uint32_t)(d) << 24)

#define MIN(a, b) ((a) < (b) ? (a) : (b))

/*----- Typedefs -----------------------------------------------------*/

/// Two samples in a word. Compiler must know that it is the same memory.
typedef uint16_t __attribute__((may_alias)) t_sample_16;

typedef struct {
    uint32_t riff;
    uint32_t riff_size;
    uint32_t wave;
    uint32_t fmt;
    uint32_t fmt_size;
    uint16_t format;
    uint16_t channels;
    uint32_t rate;
    uint32_t byte_rate;
    uint16_t frame_size;
    uint16_t bits;
    uint32_t data;
    uint32_t data_size;
} t_wav_header;

typedef char t_wav_header_size[sizeof(t_wav_header) == 44 ? 1 : -1];

typedef struct {
    t_knl_lock lock; ///< Functions can be called while the service runs.
    t_stream stream;
    volatile t_audio_file_state state;
    t_delay_state timeout;
    uint32_t start; ///< Position of the first sample in the file.
    uint32_t end;   ///< Position after the last one.
    uint8_t channels;
    uint8_t bytes; ///< Of each sample.
    uint8_t frame_size;
    uint32_t frames; ///< Exchanged with DSP.
    uint32_t lost;
} t_audio_file;

/*----- Static variable definitions ----------------------------------*/

static t_audio_file g_play;
static t_audio_file g_record;

static uint8_t g_play_buffer[BUFFER_SIZE] __attribute__((aligned(32)));
static uint8_t g_record_buffer[BUFFER_SIZE] __attribute__((aligned(32)));

// Frames for the DSP, and the same in the format of the file.
static int32_t g_samples[STEP_FRAMES * CHANNELS] __attribute__((aligned(32)));
static int32_t g_packed[STEP_FRAMES * CHANNELS] __attribute__((aligned(32)));

static uint32_t g_link_lost;

static t_delay_state g_period;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static t_status _play_start(const char *path);
static t_status _play_open(const char *path);
static t_status _record_start(const char *path, uint8_t bits, uint32_t seconds);
static t_status _record_open(const char *path, uint32_t seconds);
static void _task(void);
static void _play_task(void);
static void _record_task(void);
static uint32_t _play_step(uint32_t room);
static uint32_t _record_step(void);
static void _play_finish(t_audio_file_state state);
static t_status _record_finish(t_audio_file_state state);

static bool _active(const t_audio_file *file);
static bool _linked(const t_audio_file *file);
static bool _link_wait(t_audio_file *file);
static t_status _wav_parse(FIL *file, t_audio_file *info);
static void _wav_header(const t_audio_file *info, uint32_t size,
                        t_wav_header *header);
static void _unpack(const t_audio_file *info, uint32_t frames);
static void _pack(const t_audio_file *info, uint32_t frames);

/*----- Extern function implementations ------------------------------*/

t_status svc_audio_file_play(const char *path) {

    knl_lock(&g_play.lock);
    t_status status = _play_start(path);
    knl_unlock(&g_play.lock);

    return status;
}

t_status svc_audio_file_record(const char *path, uint8_t bits,
                               uint32_t seconds) {

    knl_lock(&g_record.lock);
    t_status status = _record_start(path, bits, seconds);
    knl_unlock(&g_record.lock);

    return status;
}

void svc_audio_file_play_stop(void) {

    knl_lock(&g_play.lock);
    _play_finish(AUDIO_FILE_STOPPED);
    knl_unlock(&g_play.lock);
}

t_status svc_audio_file_record_stop(void) {

    knl_lock(&g_record.lock);

    // If it had already ended, tell how it was.
    t_status status = _active(&g_record) ? _record_finish(AUDIO_FILE_STOPPED)
                      : g_record.state == AUDIO_FILE_FAILED ? ERROR
                                                            : SUCCESS;

    knl_unlock(&g_record.lock);

    return status;
}

t_audio_file_state svc_audio_file_play_state(void) { return g_play.state; }

t_audio_file_state svc_audio_file_record_state(void) { return g_record.state; }

uint32_t svc_audio_file_play_position(void) { return g_play.frames; }

uint32_t svc_audio_file_record_position(void) { return g_record.frames; }

uint32_t svc_audio_file_record_lost(void) { return g_record.lost; }

/*----- Static function implementations ------------------------------*/

static bool _active(const t_audio_file *file) {

    return file->state != AUDIO_FILE_STOPPED &&
           file->state != AUDIO_FILE_FAILED;
}

/// True if it is exchanging audio with the DSP.
static bool _linked(const t_audio_file *file) {

    return file->state == AUDIO_FILE_RUNNING ||
           file->state == AUDIO_FILE_ENDING;
}

static t_status _play_start(const char *path) {

    _play_finish(AUDIO_FILE_STOPPED);

    if (svc_background_add(_task) != SUCCESS ||
        svc_audio_link_claim(AUDIO_LINK_PLAY) != SUCCESS) {
        return ERROR;
    }

    if (_play_open(path) != SUCCESS) {
        svc_audio_link_release(AUDIO_LINK_PLAY);
        return ERROR;
    }

    g_play.frames = 0;
    delay_start(&g_play.timeout, OPEN_TIMEOUT_US);
    g_play.state = AUDIO_FILE_STARTING;

    return SUCCESS;
}

static t_status _play_open(const char *path) {

    FIL *file = &g_play.stream.file;

    if (f_open(file, path, FA_READ) != FR_OK) {
        return ERROR;
    }

    t_status status = _wav_parse(file, &g_play);
    f_close(file);

    if (status != SUCCESS ||
        svc_stream_open(&g_play.stream, path, g_play.start, g_play_buffer,
                        BUFFER_SIZE) != SUCCESS) {
        return ERROR;
    }

    return SUCCESS;
}

static t_status _record_start(const char *path, uint8_t bits,
                              uint32_t seconds) {

    _record_finish(AUDIO_FILE_STOPPED);

    if ((bits != 16 && bits != 24) || svc_background_add(_task) != SUCCESS ||
        svc_audio_link_claim(AUDIO_LINK_CAPTURE) != SUCCESS) {
        return ERROR;
    }

    g_record.channels = CHANNELS;
    g_record.bytes = bits / 8;
    g_record.frame_size = CHANNELS * g_record.bytes;

    if (_record_open(path, seconds) != SUCCESS) {
        svc_audio_link_release(AUDIO_LINK_CAPTURE);
        return ERROR;
    }

    g_record.frames = 0;
    g_record.lost = 0;
    delay_start(&g_record.timeout, OPEN_TIMEOUT_US);
    g_record.state = AUDIO_FILE_STARTING;

    return SUCCESS;
}

static t_status _record_open(const char *path, uint32_t seconds) {

    t_wav_header header;

    // More would not fit in a file. Also avoids an overflow below.
    uint32_t seconds_max =
        (UINT32_MAX - 0x10000) / (SAMPLE_RATE * g_record.frame_size);
    uint32_t size =
        MIN(seconds, seconds_max) * SAMPLE_RATE * g_record.frame_size;

    if (svc_stream_create(&g_record.stream, path, sizeof(header) + size,
                          g_record_buffer, BUFFER_SIZE) != SUCCESS) {
        return ERROR;
    }

    // With the reserved length. If power fails, the file can still be opened.
    _wav_header(&g_record, size, &header);
    svc_stream_write(&g_record.stream, &header, sizeof(header));

    return SUCCESS;
}

static void _task(void) {

    if (!_active(&g_play) && !_active(&g_record)) {
        return;
    }

    bool linked = _linked(&g_play) || _linked(&g_record);

    // Moving many frames at once costs less than a few each time.
    if (linked && !delay_us(&g_period)) {
        return;
    }
    delay_start(&g_period, PERIOD_US);

    bool failed = linked && svc_audio_link_update() != SUCCESS;

    // If one is being started or stopped, the other must not wait for it.
    if (_active(&g_play) && knl_try_lock(&g_play.lock)) {

        if (failed) {
            _play_finish(AUDIO_FILE_FAILED);
        } else if (_active(&g_play)) {
            _play_task();
        }
        knl_unlock(&g_play.lock);
    }

    if (_active(&g_record) && knl_try_lock(&g_record.lock)) {

        if (failed) {
            _record_finish(AUDIO_FILE_FAILED);
        } else if (_active(&g_record)) {
            _record_task();
        }
        knl_unlock(&g_record.lock);
    }
}

static void _play_task(void) {

    uint32_t level;

    if (svc_stream_failed(&g_play.stream)) {
        _play_finish(AUDIO_FILE_FAILED);
        return;
    }

    if (g_play.state == AUDIO_FILE_STARTING) {

        uint32_t wanted = MIN(AUDIO_LINK_FRAMES * g_play.frame_size,
                              g_play.end - g_play.start);

        if (!_link_wait(&g_play) ||
            svc_stream_available(&g_play.stream) < wanted) {
            return;
        }

        if (svc_audio_link_update() != SUCCESS) {
            _play_finish(AUDIO_FILE_FAILED);
            return;
        }
    }

    level = svc_audio_link_play_level();

    if (level > AUDIO_LINK_FRAMES) {
        level = 0; // Service starts again from where the DSP is.
    }

    if (g_play.state != AUDIO_FILE_ENDING) {

        uint32_t count;

        do {
            count = _play_step(AUDIO_LINK_FRAMES - level);
            level += count;
        } while (count);
    }

    switch (g_play.state) {

    case AUDIO_FILE_STARTING:
        g_play.state = AUDIO_FILE_RUNNING;

        if (svc_audio_link_start(AUDIO_LINK_PLAY) != SUCCESS) {
            _play_finish(AUDIO_FILE_FAILED);
        }
        break;

    case AUDIO_FILE_RUNNING:
        if (svc_stream_position(&g_play.stream) >= g_play.end &&
            g_play.frames % DSP_BLOCK_FRAMES == 0) {
            g_play.state = AUDIO_FILE_ENDING;
        }
        break;

    case AUDIO_FILE_ENDING:
        if (level < DSP_BLOCK_FRAMES) {
            _play_finish(AUDIO_FILE_STOPPED);
        }
        break;

    default:
        break;
    }
}

/// Returns how many frames were sent to the DSP.
static uint32_t _play_step(uint32_t room) {

    uint32_t rest = g_play.end - svc_stream_position(&g_play.stream);
    uint32_t available = MIN(svc_stream_available(&g_play.stream), rest);
    uint32_t frames = available / g_play.frame_size;
    uint32_t total;

    if (rest / g_play.frame_size >= AUDIO_LINK_BURST_FRAMES) {

        frames = MIN(frames, MIN(room, STEP_FRAMES));
        frames -= frames % AUDIO_LINK_BURST_FRAMES;
        total = frames;

        if (total == 0) {
            return 0;
        }

    } else {

        // Last ones. DSP takes whole blocks, so complete it with silence.
        uint32_t started = g_play.frames % DSP_BLOCK_FRAMES;

        total = DSP_BLOCK_FRAMES - started;

        if ((rest == 0 && started == 0) || available < rest || total > room) {
            return 0;
        }
        memset(g_samples, 0, sizeof(g_samples));
        memset(g_packed, 0, sizeof(g_packed));
    }

    svc_stream_read(&g_play.stream, g_packed, frames * g_play.frame_size);
    _unpack(&g_play, frames);

    if (svc_audio_link_play(g_samples, total) != total) {
        _play_finish(AUDIO_FILE_FAILED);
        return 0;
    }

    g_play.frames += total;

    return total;
}

static void _play_finish(t_audio_file_state state) {

    if (!_active(&g_play)) {
        return;
    }

    svc_audio_link_release(AUDIO_LINK_PLAY);
    svc_stream_close(&g_play.stream, NULL, 0);

    g_play.state = state;
}

static void _record_task(void) {

    if (g_record.state == AUDIO_FILE_STARTING) {

        if (!_link_wait(&g_record)) {
            return;
        }

        if (svc_audio_link_start(AUDIO_LINK_CAPTURE) != SUCCESS) {
            _record_finish(AUDIO_FILE_FAILED);
            return;
        }

        g_link_lost = svc_audio_link_lost();
        g_record.state = AUDIO_FILE_RUNNING;
        return;
    }

    while (_record_step()) {
    }

    if (svc_stream_failed(&g_record.stream)) {
        _record_finish(AUDIO_FILE_FAILED);

    } else if (svc_stream_end(&g_record.stream)) {
        _record_finish(AUDIO_FILE_STOPPED);
    }
}

/// Returns how many frames were taken from the DSP.
static uint32_t _record_step(void) {

    uint32_t frames = svc_audio_link_capture(g_samples, STEP_FRAMES);

    if (frames == 0) {
        return 0;
    }

    uint32_t lost = svc_audio_link_lost();

    g_record.lost += lost - g_link_lost;
    g_link_lost = lost;

    uint32_t room =
        svc_stream_available(&g_record.stream) / g_record.frame_size;
    uint32_t count = MIN(frames, room);

    _pack(&g_record, count);
    svc_stream_write(&g_record.stream, g_packed, count * g_record.frame_size);

    g_record.frames += count;

    if (!svc_stream_end(&g_record.stream)) {
        // Card did not finish in time.
        g_record.lost += frames - count;
    }

    return frames;
}

static t_status _record_finish(t_audio_file_state state) {

    t_wav_header header;

    if (!_active(&g_record)) {
        return SUCCESS;
    }

    svc_audio_link_release(AUDIO_LINK_CAPTURE);

    _wav_header(&g_record, g_record.frames * g_record.frame_size, &header);

    t_status status =
        svc_stream_close(&g_record.stream, &header, sizeof(header));

    g_record.state = status == SUCCESS ? state : AUDIO_FILE_FAILED;

    return status;
}

/// True when DSP is ready. Stops if it takes too long.
static bool _link_wait(t_audio_file *file) {

    t_status status = svc_audio_link_open();

    if (status == SUCCESS) {
        return true;
    }

    if (status == ERROR || delay_us(&file->timeout)) {

        if (file == &g_play) {
            _play_finish(AUDIO_FILE_FAILED);
        } else {
            _record_finish(AUDIO_FILE_FAILED);
        }
    }

    return false;
}

static t_status _wav_parse(FIL *file, t_audio_file *info) {

    uint32_t chunk[3];
    UINT done;
    bool known = false;

    if (f_read(file, chunk, 12, &done) != FR_OK || done != 12 ||
        chunk[0] != FOURCC('R', 'I', 'F', 'F') ||
        chunk[2] != FOURCC('W', 'A', 'V', 'E')) {
        return ERROR;
    }

    while (f_read(file, chunk, 8, &done) == FR_OK && done == 8) {

        uint32_t start = f_tell(file);
        uint32_t size = chunk[1];

        if (chunk[0] == FOURCC('d', 'a', 't', 'a')) {

            // Some programs leave a length of 0 or -1 if they were stopped.
            uint32_t rest = f_size(file) - start;

            if (size == 0 || size > rest) {
                size = rest;
            }

            info->start = start;
            info->end = start;

            if (known) {
                info->end += size - size % info->frame_size;
            }

            return known && size ? SUCCESS : ERROR;
        }

        if (chunk[0] == FOURCC('f', 'm', 't', ' ')) {

            // Extensible has the actual format after 24 bytes.
            uint16_t fmt[13] = {0};

            if (size < 16 ||
                f_read(file, fmt, MIN(size, sizeof(fmt)), &done) != FR_OK) {
                return ERROR;
            }

            uint16_t format = fmt[0] == WAV_EXTENSIBLE ? fmt[12] : fmt[0];
            uint32_t rate = fmt[2] | (uint32_t)fmt[3] << 16;
            uint16_t bits = fmt[7];

            known = format == WAV_PCM && rate == SAMPLE_RATE &&
                    (fmt[1] == 1 || fmt[1] == 2) &&
                    (bits == 16 || bits == 24 || bits == 32) &&
                    fmt[6] == fmt[1] * bits / 8;

            if (!known) {
                return ERROR;
            }

            info->channels = fmt[1];
            info->bytes = bits / 8;
            info->frame_size = fmt[6];
        }

        // Chunks have an even length.
        if (size > f_size(file) - start ||
            f_lseek(file, start + size + (size & 1)) != FR_OK) {
            return ERROR;
        }
    }

    return ERROR;
}

static void _wav_header(const t_audio_file *info, uint32_t size,
                        t_wav_header *header) {

    *header = (t_wav_header){
        .riff = FOURCC('R', 'I', 'F', 'F'),
        .riff_size = sizeof(*header) - 8 + size,
        .wave = FOURCC('W', 'A', 'V', 'E'),
        .fmt = FOURCC('f', 'm', 't', ' '),
        .fmt_size = 16,
        .format = WAV_PCM,
        .channels = info->channels,
        .rate = SAMPLE_RATE,
        .byte_rate = SAMPLE_RATE * info->frame_size,
        .frame_size = info->frame_size,
        .bits = 8 * info->bytes,
        .data = FOURCC('d', 'a', 't', 'a'),
        .data_size = size,
    };
}

/// From the file to 32 bits and two channels. At 24 bits it converts groups of
/// 4 samples, so it can go up to 3 past the end.
static void _unpack(const t_audio_file *info, uint32_t frames) {

    uint32_t count = frames * info->channels;
    uint32_t *out = (uint32_t *)g_samples;

    if (info->bytes == 2) {

        const t_sample_16 *in = (const t_sample_16 *)g_packed;

        for (uint32_t i = 0; i < count; i++) {
            out[i] = (uint32_t)in[i] << 16;
        }

    } else if (info->bytes == 3) {

        const uint32_t *in = (const uint32_t *)g_packed;

        for (uint32_t i = 0; i < count; i += 4) {

            uint32_t a = *in++;
            uint32_t b = *in++;
            uint32_t c = *in++;

            *out++ = a << 8;
            *out++ = (a >> 16 & 0xff00) | b << 16;
            *out++ = (b >> 8 & 0xffff00) | c << 24;
            *out++ = c & 0xffffff00;
        }

    } else {
        memcpy(g_samples, g_packed, count * sizeof(g_samples[0]));
    }

    if (info->channels == 1) {

        // Same in both. Backwards, not to write over those still needed.
        for (uint32_t i = count; i-- > 0;) {
            g_samples[2 * i + 1] = g_samples[i];
            g_samples[2 * i] = g_samples[i];
        }
    }
}

/// From 32 bits to the format of the file. Also in groups of 4 at 24 bits.
static void _pack(const t_audio_file *info, uint32_t frames) {

    uint32_t count = frames * CHANNELS;
    const uint32_t *in = (const uint32_t *)g_samples;

    if (info->bytes == 2) {

        t_sample_16 *out = (t_sample_16 *)g_packed;

        for (uint32_t i = 0; i < count; i++) {
            out[i] = in[i] >> 16;
        }

    } else {

        uint32_t *out = (uint32_t *)g_packed;

        for (uint32_t i = 0; i < count; i += 4) {

            uint32_t a = *in++;
            uint32_t b = *in++;
            uint32_t c = *in++;
            uint32_t d = *in++;

            *out++ = a >> 8 | (b << 16 & 0xff000000);
            *out++ = b >> 16 | (c << 8 & 0xffff0000);
            *out++ = c >> 24 | (d & 0xffffff00);
        }
    }
}

/*----- End of file --------------------------------------------------*/
