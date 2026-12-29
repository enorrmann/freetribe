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
 * @file    measure.c
 *
 * @brief   Measures of the hardware, each one adds its lines to the report.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "freetribe.h"

#include "FreeRTOS.h"

#include "task.h"

#include "ff.h"

#include "hw_types.h"
#include "soc_AM1808.h"

#include "ft_arm.h"
#include "ft_audio_link.h"

#include "per_edma.h"
#include "per_gpio.h"
#include "per_mmcsd.h"

#include "dev_flash.h"
#include "dev_sd.h"

#include "svc_audio_link.h"
#include "svc_background.h"
#include "svc_ipc.h"
#include "svc_storage.h"
#include "svc_usb_audio.h"

#include "measure.h"
#include "report.h"

/*----- Macros -------------------------------------------------------*/

// Counts of the timer of delays in each microsecond.
#define COUNTS_PER_US 150

#define BUFFER_SIZE 0x20000

#define FILE_NAME "DIAG.BIN"
#define FILE_SIZE 0x400000

// Part of the card for the long read, a multiple of the previous one, and how
// long to wait for a card that stopped answering.
#define LONG_SIZE 0x4000000
#define LOST_MS 10000

// Not used by the kernel nor by the page table of the loader.
#define OC_RAM_FREE 0x80010000
#define OC_RAM_SIZE 0x8000

#define DSP_SDRAM_SIZE 0x2000000
#define DSP_SDRAM_STEP 0x100000

// Firmware of Korg uses almost 8 MB. Last byte of the identifier is the size.
#define FLASH_SIZE_MIN 23

// Never written again once it is complete.
#define BACKUP_FILE "FLASH.BIN"
#define BACKUP_PART "FLASH.NEW"

// Boot sector, then the firmware, then its data.
#define FLASH_FIRMWARE 0x20000
#define FLASH_DATA 0x220000

// First word of a boot sector that the processor accepts.
#define BOOT_MAGIC 0x41504954

#define REGISTER(address) ((uint32_t)HWREG(address))

#define PLL(n, offset) REGISTER(SOC_PLLC_##n##_REGS + (offset))
#define PLLM 0x110
#define PREDIV 0x114
#define PLLDIV1 0x118
#define PLLDIV3 0x120
#define POSTDIV 0x128

#define CFGCHIP(n) REGISTER(SOC_SYSCFG_0_REGS + 0x17c + 4 * (n))
#define PINMUX(n) REGISTER(SOC_SYSCFG_0_REGS + 0x120 + 4 * (n))
#define GPIO_IN(pair) REGISTER(SOC_GPIO_0_REGS + 0x20 + 0x28 * (pair))
#define EMIFA(offset) REGISTER(SOC_EMIFA_0_REGS + (offset))
#define DDR(offset) REGISTER(SOC_DDR2_0_CTRL_REGS + (offset))

/*----- Typedefs -----------------------------------------------------*/

typedef struct {
    uint8_t bank;
    uint8_t pin;
} t_pin;

/*----- Static function prototypes -----------------------------------*/

static void _cpu(void);
static void _registers(void);
static void _memory(void);
static void _dsp(void);
static void _ipc(void);
static void _dsp_sdram(void);
static void _audio(void);
static void _flash(void);
static void _card(void);
static void _card_notice(void);
static void _card_long(void);
static uint32_t _card_pass(uint32_t clock, uint32_t blocks);
static void _card_errors(void);
static void _backup_notice(void);
static void _backup(void);
static void _scheduler(void);
static void _usb(void);

static void _card_problem(void);
static void _run(uint32_t ms);
static t_status _backup_write(void);
static t_status _backup_compare(const char *path, uint32_t changes[3]);
static uint32_t _spin(uint32_t loops);
static uint32_t _speed(uint32_t bytes, uint32_t counts);
static uint32_t _divider(uint32_t value);
static void _fill(uint32_t *buffer, uint32_t length, uint32_t seed);
static uint32_t _compare(const uint32_t *buffer, uint32_t length,
                         uint32_t seed);
static void _read_all(const void *src, uint32_t length);
static void _write_all(void *dest, uint32_t length);
static void _speeds(const char *name, void *a, void *b, uint32_t length);
static void _copied(void *context, t_status status);
static void _profile(uint32_t period, uint32_t cycles);
static uint16_t _blocks(void);
static void _switch_task(void *parameters);

/*----- Static variable definitions ----------------------------------*/

static void (*const g_measures[])(void) = {
    _cpu,         _registers, _memory,        _dsp,    _ipc,
    _dsp_sdram,   _audio,     _flash,         _card,   _card_notice,
    _card_long,   _backup_notice, _backup,    _scheduler, _usb,
};

static uint32_t g_next = 0;

// Function is not known, or only guessed. See architecture.md.
static const t_pin g_pins[] = {{8, 15}, {6, 6},  {6, 11}, {7, 11},
                               {7, 13}, {4, 0},  {4, 1},  {6, 1}};

#define PIN_COUNT (sizeof(g_pins) / sizeof(g_pins[0]))

static bool g_levels[PIN_COUNT];
static uint32_t g_pin_changes;

static uint32_t g_loader_ce2cfg;
static uint32_t g_loader_awcc;

static uint32_t g_a[BUFFER_SIZE / 4] __attribute__((aligned(32)));
static uint32_t g_b[BUFFER_SIZE / 4] __attribute__((aligned(32)));
static uint32_t g_file[FILE_SIZE / 4] __attribute__((aligned(32)));

// If a part was read before, and its sum.
static uint32_t g_sums[LONG_SIZE / FILE_SIZE][2];

static volatile bool g_copied;

static volatile uint32_t g_answers;
static uint32_t g_period;
static uint32_t g_cycles;

static volatile uint32_t g_switches;

static uint32_t g_flash_size;

static t_usb_audio_status g_usb;
static t_delay_state g_watch;

/*----- Extern variable definitions ----------------------------------*/

/// Bytes of each copy. Tests make it smaller, the emulator is slow.
volatile uint32_t g_diag_copy_limit = 0xffffffff;

/*----- Extern function implementations ------------------------------*/

void measure_init(void) {

    g_loader_ce2cfg = EMIFA(0x10);
    g_loader_awcc = EMIFA(0x04);

    svc_dsp_register_callback(MSG_TYPE_SYSTEM, SYSTEM_PROFILE, _profile);
}

bool measure_next(void) {

    if (g_next == sizeof(g_measures) / sizeof(g_measures[0])) {
        return false;
    }

    g_measures[g_next++]();

    return true;
}

void measure_watch(void) {

    t_usb_audio_status now;

    for (uint32_t i = 0; i < PIN_COUNT; i++) {

        bool level = per_gpio_get(g_pins[i].bank, g_pins[i].pin);

        // Something that never stops would fill the text.
        if (level != g_levels[i] && g_pin_changes < 100) {
            g_levels[i] = level;
            g_pin_changes++;
            report("GP%u[%u] = %u", g_pins[i].bank, g_pins[i].pin, level);
        }
    }

    if (!delay_us(&g_watch)) {
        return;
    }
    delay_start(&g_watch, 1000000);

    svc_usb_audio_status(&now);

    if (now.connected != g_usb.connected || now.playing != g_usb.playing ||
        now.recording != g_usb.recording || now.play_gaps != g_usb.play_gaps ||
        now.record_gaps != g_usb.record_gaps || now.errors != g_usb.errors) {

        g_usb = now;
        report("USB %s%s%s", now.connected ? "connected" : "alone",
               now.playing ? " play" : "", now.recording ? " rec" : "");
        report(" gaps %lu %lu err %lu", now.play_gaps, now.record_gaps,
               now.errors);
    }
}

/*----- Static function implementations ------------------------------*/

static void _cpu(void) {

    const uint32_t loops = 100000;

    report("Freetribe diagnostics");
    report("-- CPU");

    // Two instructions which take 4 cycles, always from cache.
    uint32_t state = arm_irq_save();
    uint32_t alone = _spin(loops);
    arm_irq_restore(state);

    uint32_t mhz = 4 * loops * COUNTS_PER_US / (alone / 10);
    report_check(mhz > 2970 && mhz < 3030, "Clock   %lu.%lu MHz", mhz / 10,
                 mhz % 10);

    // What interrupts take when there is nothing to do.
    uint32_t shared = 0;
    for (uint32_t i = 0; i < 40; i++) {
        shared += _spin(loops);
    }
    uint32_t extra = shared > 40 * alone ? shared - 40 * alone : 0;
    report("Interrupts %lu.%02lu %%", extra / (shared / 100),
           extra / (shared / 10000) % 100);

    report("ID    %08lx", arm_cp15_main_id());
    report("Cache %08lx", arm_cp15_cache_type());
    report("Ctrl  %08lx", arm_cp15_control());
    report("Table %08lx", arm_cp15_ttb());
}

static void _registers(void) {

    uint32_t emifa = 240 * ((PLL(0, PLLM) & 31) + 1) /
                     _divider(PLL(0, PREDIV)) / _divider(PLL(0, POSTDIV)) /
                     _divider(PLL(0, PLLDIV3));
    uint32_t ddr = 240 * ((PLL(1, PLLM) & 31) + 1) / _divider(PLL(1, POSTDIV)) /
                   _divider(PLL(1, PLLDIV1)) / 2;

    // This bit selects PLL0 divided by 4.5.
    if (CFGCHIP(3) & (1 << 2)) {
        emifa = 240 * ((PLL(0, PLLM) & 31) + 1) * 2 / 9;
    }

    report("-- Clocks and pins");
    report("EMIFA %lu.%lu MHz", emifa / 10, emifa % 10);
    report("DDR   %lu.%lu MHz", ddr / 10, ddr % 10);

    for (uint32_t i = PLLM; i <= POSTDIV; i += 4) {
        report("PLL%03lx %04lx %04lx", i, PLL(0, i) & 0xffff,
               PLL(1, i) & 0xffff);
    }

    report("CE2CFG  %08lx", g_loader_ce2cfg);
    report("AWCC    %08lx", g_loader_awcc);
    report("SDCR    %08lx", DDR(0x08));
    report("SDRCR   %08lx", DDR(0x0c));
    report("SDTIMR1 %08lx", DDR(0x10));
    report("SDTIMR2 %08lx", DDR(0x14));

    for (uint32_t i = 0; i < 5; i++) {
        report("CFGCHIP%lu %08lx", i, CFGCHIP(i));
    }
    for (uint32_t i = 0; i < 20; i++) {
        report("PINMUX%-2lu %08lx", i, PINMUX(i));
    }
    for (uint32_t i = 0; i < 5; i++) {
        report("GPIO%lu%lu %08lx", 2 * i, 2 * i + 1, GPIO_IN(i));
    }

    for (uint32_t i = 0; i < PIN_COUNT; i++) {
        g_levels[i] = per_gpio_get(g_pins[i].bank, g_pins[i].pin);
        report("GP%u[%u] = %u", g_pins[i].bank, g_pins[i].pin, g_levels[i]);
    }
}

static void _memory(void) {

    uint32_t count;
    t_delay_state timeout;

    report("-- Memory");

    _speeds("DDR", g_a, g_b, BUFFER_SIZE);
    _speeds("OCRAM", (void *)OC_RAM_FREE, (void *)(OC_RAM_FREE + OC_RAM_SIZE),
            OC_RAM_SIZE);
    _speeds("Cache", g_a, g_b, 0x1000);

    // Interrupt sets the flag, so this includes it.
    g_copied = false;
    delay_start(&timeout, 100000);
    count = delay_get_current_count();

    if (per_edma_copy_start(g_b, g_a, EDMA_COPY_MAX, _copied, NULL) ==
        SUCCESS) {
        while (!g_copied && !delay_us(&timeout)) {
        }
    }
    count = delay_get_elapsed_cycles(&count);
    report_check(g_copied, "EDMA copy %lu MB/s", _speed(EDMA_COPY_MAX, count));
}

static void _dsp(void) {

    uint32_t asked = 200;
    uint32_t missing = 0;
    uint32_t total = 0;

    report("-- DSP");
    report_check(svc_dsp_alive(), "DSP %s",
                 svc_dsp_alive() ? "answers" : "is silent");

    for (uint32_t i = 0; i < asked; i++) {

        t_delay_state timeout;
        uint32_t before = g_answers;
        uint32_t start = delay_get_current_count();

        svc_dsp_get_profile();
        delay_start(&timeout, 5000);

        while (g_answers == before && !delay_us(&timeout)) {
            svc_dsp_task();
        }

        if (g_answers == before) {
            missing++;
        } else {
            total += delay_get_elapsed_cycles(&start);
        }
    }

    report_check(missing == 0, "SPI lost %lu of %lu", missing, asked);
    report("SPI answer %lu us", total / asked / COUNTS_PER_US);

    if (g_period == 0) {
        return;
    }

    // Blocks have 16 frames, 3000 each second.
    uint32_t khz = g_period * 3;
    report_check(khz > 510000 && khz < 522000, "Core  %lu.%03lu MHz",
                 khz / 1000, khz % 1000);
    report("CLKIN %lu.%03lu MHz", khz / 21 / 1000, khz / 21 % 1000);
    report("Module %lu.%lu %%", g_cycles * 100 / g_period,
           g_cycles * 1000 / g_period % 10);
}

static void _ipc(void) {

    uint32_t errors = 0;
    uint32_t write = 0;
    uint32_t read = 0;

    report("-- Host DMA");

    if (svc_ipc_open() != SUCCESS) {
        report_check(false, "Port is not ready");
        return;
    }

    for (uint32_t i = 0; i < 8; i++) {

        _fill(g_a, BUFFER_SIZE, i + 1);

        uint32_t count = delay_get_current_count();

        if (svc_ipc_write(0x1000, g_a, BUFFER_SIZE) != SUCCESS) {
            errors++;
        }
        write += delay_get_elapsed_cycles(&count);

        if (svc_ipc_read(0x1000, g_b, BUFFER_SIZE) != SUCCESS) {
            errors++;
        }
        read += delay_get_elapsed_cycles(&count);

        errors += _compare(g_b, BUFFER_SIZE, i + 1);
    }

    report("Write %lu MB/s", _speed(8 * BUFFER_SIZE, write));
    report("Read  %lu MB/s", _speed(8 * BUFFER_SIZE, read));
    report_check(errors == 0, "Errors %lu", errors);
}

/// Refresh of all rows, and address lines.
static void _dsp_sdram(void) {

    uint32_t errors = 0;

    report("-- SDRAM of the DSP");

    for (uint32_t a = 0; a < DSP_SDRAM_SIZE; a += DSP_SDRAM_STEP) {
        _fill(g_a, 0x8000, a + 5);
        errors += svc_ipc_write(a, g_a, 0x8000) != SUCCESS;
    }

    _run(2000);

    for (uint32_t a = 0; a < DSP_SDRAM_SIZE; a += DSP_SDRAM_STEP) {
        errors += svc_ipc_read(a, g_b, 0x8000) != SUCCESS;
        errors += _compare(g_b, 0x8000, a + 5);
    }

    report_check(errors == 0, "Errors after 2 s %lu", errors);
}

static void _audio(void) {

    // One period of 480 Hz, soft.
    static int32_t tone[100][2];

    t_delay_state timeout;

    report("-- Audio");

    svc_audio_link_open();
    delay_start(&timeout, 100000);

    while (svc_audio_link_open() != SUCCESS && !delay_us(&timeout)) {
        svc_dsp_task();
    }

    if (svc_audio_link_open() != SUCCESS) {
        report_check(false, "Link does not open");
        return;
    }

    // From one block to another, to know the time of both exactly.
    uint16_t first = _blocks();
    uint32_t start = delay_get_current_count();

    _run(900); // Timer turns around after one second.

    uint32_t frames = (uint16_t)(_blocks() - first) * 16;
    uint32_t counts = delay_get_elapsed_cycles(&start);
    uint32_t rate = (uint64_t)frames * COUNTS_PER_US * 10000000 / counts;
    report_check(rate > 479000 && rate < 481000, "Rate %lu.%lu Hz", rate / 10,
                 rate % 10);

    for (uint32_t i = 0; i < 100; i++) {
        // Parabolas are close enough to a sine.
        int32_t x = i < 50 ? i : i - 50;
        int32_t y = x * (50 - x) * 200000;
        tone[i][0] = tone[i][1] = i < 50 ? y : -y;
    }

    if (svc_audio_link_claim(AUDIO_LINK_PLAY) != SUCCESS) {
        report_check(false, "Link is in use");
        return;
    }

    uint32_t position = 0;
    uint16_t underruns = svc_audio_link_underruns();
    bool started = false;

    delay_start(&timeout, 1000000);

    while (!delay_us(&timeout)) {

        svc_audio_link_update();

        while (svc_audio_link_play_level() < 384) {
            uint32_t done = svc_audio_link_play(tone[position], 100 - position);
            if (done == 0) {
                break;
            }
            position = (position + done) % 100;
        }

        if (!started) {
            started = svc_audio_link_start(AUDIO_LINK_PLAY) == SUCCESS;
        }
        _run(1);
    }

    svc_audio_link_update();
    underruns = svc_audio_link_underruns() - underruns;
    svc_audio_link_release(AUDIO_LINK_PLAY);

    report_check(started && underruns == 0, "Tone, %u gaps", underruns);
}

static void _flash(void) {

    uint32_t id = flash_id();
    uint32_t size = id & 0xff;
    bool good = size >= FLASH_SIZE_MIN && size < 32;

    report("-- Flash");
    report_check(good, "ID %06lx", id);

    if (good) {
        g_flash_size = 1UL << size;
        report("Size %lu MB", g_flash_size >> 20);
    }
}

/// Why files can not be used. An empty socket is not an error.
static void _card_problem(void) {

    bool inserted = dev_sd_inserted();

    report_check(!inserted, dev_sd_ready() ? "Card has no FAT"
                            : inserted     ? "Card does not answer"
                                           : "No card");
}

static void _card(void) {

    t_sd_info info;
    uint32_t length;
    uint32_t count;
    uint32_t size =
        g_diag_copy_limit < FILE_SIZE ? g_diag_copy_limit : FILE_SIZE;

    report("-- SD card");

    if (svc_storage_mount() != SUCCESS) {
        _card_problem();
        return;
    }

    _fill(g_file, size, 77);

    // Too long for the timer of delays.
    count = systick_get();
    t_status status = svc_storage_save(FILE_NAME, g_file, size);
    count = systick_get() - count;

    report_check(status == SUCCESS, "Write %lu KB/s",
                 size / 1024 * 1000 / (count + 1));

    memset(g_file, 0, size);

    count = systick_get();
    status = svc_storage_load(FILE_NAME, g_file, size, &length);
    count = systick_get() - count;

    report_check(status == SUCCESS, "Read  %lu KB/s",
                 size / 1024 * 1000 / (count + 1));

    uint32_t errors = _compare(g_file, size, 77);
    report_check(errors == 0, "Errors %lu", errors);

    f_unlink(FILE_NAME);

    dev_sd_info(&info);
    report("%lu MB, %lu kHz", info.blocks / 2048, info.clock / 1000);
    report("%s speed, %s", info.high_speed ? "High" : "Normal",
           info.high_capacity ? "SDHC" : "SDSC");
    report_check(info.retries == 0 && info.slowdowns == 0,
                 "Retries %lu slower %lu", info.retries, info.slowdowns);
    report("BSYDNE seen %lu", per_mmcsd_busy_events());
}

/// On the screen before the long read, which takes half a minute.
static void _card_notice(void) {

    report("-- SD long read");
    report("Reading, please wait");
}

/// Same part of the card many times, at all speeds. Writes nothing.
static void _card_long(void) {

    // Speed from which errors are not of the bus is the last one.
    static const struct {
        uint32_t clock;
        uint32_t passes;
    } steps[] = {{37500000, 3}, {25000000, 2}, {12500000, 1}};

    t_sd_info info;
    uint32_t errors = 0;

    if (!dev_sd_ready()) {
        _card_problem();
        return;
    }

    dev_sd_info(&info);

    uint32_t blocks = LONG_SIZE / SD_BLOCK_SIZE;

    if (blocks > info.blocks) {
        blocks = info.blocks;
    }
    if (blocks > g_diag_copy_limit / SD_BLOCK_SIZE) {
        blocks = g_diag_copy_limit / SD_BLOCK_SIZE;
    }

    memset(g_sums, 0, sizeof(g_sums));

    for (uint32_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {

        if (steps[i].clock > info.clock) {
            continue; // Card is not that fast.
        }
        for (uint32_t k = 0; k < steps[i].passes; k++) {
            errors += _card_pass(steps[i].clock, blocks);
        }
    }

    report_check(errors == 0, "Card errors %lu", errors);
    _card_errors();
}

/// Returns all errors, including those solved by trying again.
static uint32_t _card_pass(uint32_t clock, uint32_t blocks) {

    uint32_t before = dev_sd_error_count();
    uint32_t failed = 0;
    uint32_t different = 0;
    uint32_t longest = 0;
    uint32_t part = FILE_SIZE / SD_BLOCK_SIZE;

    // Driver has nothing in progress.
    clock = per_mmcsd_set_clock(clock);

    for (uint32_t i = 0; i * part < blocks; i++) {

        uint32_t block = i * part;
        uint32_t count = blocks - block < part ? blocks - block : part;
        uint32_t sum = 0;

        if (dev_sd_read(block, g_file, count) != SUCCESS) {

            failed++;

            // How long until it answers, if it does.
            uint32_t start = systick_get();

            while (!dev_sd_ready() && dev_sd_init() != SUCCESS &&
                   systick_get() - start < LOST_MS) {
            }
            start = systick_get() - start;
            longest = start > longest ? start : longest;

            if (!dev_sd_ready()) {
                break;
            }
            per_mmcsd_set_clock(clock);
            continue;
        }

        for (uint32_t k = 0; k < count * SD_BLOCK_SIZE / 4; k++) {
            sum = (sum ^ g_file[k]) * 0x01000193; // FNV-1a, with words.
        }

        // Every pass has to give the same as the first one.
        if (!g_sums[i][0]) {
            g_sums[i][0] = 1;
            g_sums[i][1] = sum;
        } else if (g_sums[i][1] != sum) {
            different++;
        }
    }

    uint32_t errors = dev_sd_error_count() - before;

    report("%5lu kHz %lu errors", clock / 1000, errors);

    if (failed) {
        report(" %lu lost, %lu ms", failed, longest);
    }
    if (different) {
        report(" %lu different", different);
    }

    return errors + failed + different;
}

/// Details of the last ones, to know who is wrong.
static void _card_errors(void) {

    uint32_t count = dev_sd_error_count();
    uint32_t i = count > SD_ERRORS ? count - SD_ERRORS : 0;

    for (; i < count; i++) {

        t_sd_error e;
        dev_sd_error(i, &e);

        report("%lu: CMD%u %04lx %lu", i, e.command, e.events, e.clock / 1000);
        report(" %lu+%lu -%u", e.block, e.count, e.left);
        report("%08lx %u%s%s", e.card, e.answer_ms, e.lost ? " lost" : "",
               e.inserted ? "" : " out");
    }
}

/// On the screen before the copy, which takes several seconds.
static void _backup_notice(void) {

    report("-- Flash backup");
    report("Reading, please wait");
}

/// Copy the whole flash to the card. If there is a copy, compare with it.
static void _backup(void) {

    uint32_t changes[3] = {0};
    uint32_t magic = 0;

    if (g_flash_size > g_diag_copy_limit) {
        g_flash_size = g_diag_copy_limit;
    }

    if (g_flash_size == 0) {
        report("Unknown flash");
        return;
    }

    if (!svc_storage_ready()) {
        _card_problem();
        return;
    }

    if (flash_read(0, (uint8_t *)&magic, sizeof(magic)) != SUCCESS) {
        magic = 0;
    }
    report_check(magic == BOOT_MAGIC, "Boot sector %08lx", magic);

    int64_t size = svc_storage_size(BACKUP_FILE);

    if (size < 0) {

        uint32_t count = systick_get();
        t_status status = _backup_write();
        count = systick_get() - count;

        // Reads both again, so an error in any of them is seen.
        if (status == SUCCESS) {
            status = _backup_compare(BACKUP_PART, changes);
        }

        if (status == SUCCESS && !(changes[0] | changes[1] | changes[2]) &&
            f_rename(BACKUP_PART, BACKUP_FILE) == FR_OK) {

            report("Saved " BACKUP_FILE);
            report("Copy  %lu KB/s", g_flash_size / 1024 * 1000 / (count + 1));

        } else {
            f_unlink(BACKUP_PART);
            report_check(false, "Not saved");
        }
        return;
    }

    if (size != g_flash_size ||
        _backup_compare(BACKUP_FILE, changes) != SUCCESS) {
        report_check(false, "Bad " BACKUP_FILE);
        return;
    }

    report("Bytes changed since");
    report("the copy:");
    report_check(changes[0] == 0, "Boot     %lu", changes[0]);
    report("Firmware %lu", changes[1]);
    report("Data     %lu", changes[2]);
}

static t_status _backup_write(void) {

    static FIL file;

    t_status status = SUCCESS;
    UINT done;

    if (f_open(&file, BACKUP_PART, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
        return ERROR;
    }

    for (uint32_t a = 0; a < g_flash_size && status == SUCCESS;
         a += BUFFER_SIZE) {

        if (flash_read(a, (uint8_t *)g_a, BUFFER_SIZE) != SUCCESS ||
            f_write(&file, g_a, BUFFER_SIZE, &done) != FR_OK ||
            done != BUFFER_SIZE) {
            status = ERROR;
        }
    }

    if (f_close(&file) != FR_OK) {
        status = ERROR;
    }

    return status;
}

/// Count different bytes of boot sector, firmware and data.
static t_status _backup_compare(const char *path, uint32_t changes[3]) {

    static FIL file;

    t_status status = SUCCESS;
    UINT done;

    if (f_open(&file, path, FA_READ) != FR_OK) {
        return ERROR;
    }

    for (uint32_t a = 0; a < g_flash_size && status == SUCCESS;
         a += BUFFER_SIZE) {

        const uint8_t *x = (const uint8_t *)g_a;
        const uint8_t *y = (const uint8_t *)g_b;

        uint32_t *count = &changes[a < FLASH_FIRMWARE ? 0
                                   : a < FLASH_DATA   ? 1
                                                      : 2];

        if (f_read(&file, g_a, BUFFER_SIZE, &done) != FR_OK ||
            done != BUFFER_SIZE ||
            flash_read(a, (uint8_t *)g_b, BUFFER_SIZE) != SUCCESS) {
            status = ERROR;
            break;
        }

        if (memcmp(x, y, BUFFER_SIZE) != 0) {
            for (uint32_t i = 0; i < BUFFER_SIZE; i++) {
                *count += x[i] != y[i];
            }
        }
    }

    f_close(&file);

    return status;
}

static void _scheduler(void) {

    const uint32_t turns = 2000;

    report("-- Scheduler");

    vTaskStartScheduler();
    vTaskPrioritySet(NULL, 5);

    TaskHandle_t other = NULL;

    if (xTaskCreate(_switch_task, "switch", 256, xTaskGetCurrentTaskHandle(), 6,
                    &other) != pdPASS) {
        report_check(false, "No memory");
        return;
    }

    uint32_t count = delay_get_current_count();

    for (uint32_t i = 0; i < turns; i++) {
        xTaskNotifyGive(other);
    }
    count = delay_get_elapsed_cycles(&count);

    vTaskDelete(other);
    vTaskPrioritySet(NULL, 0);

    // CPU is twice as fast as the timer, and each turn goes and returns.
    report_check(g_switches == turns, "Switch %lu cycles", count / turns);
    report("Heap free %lu KB", (uint32_t)xPortGetFreeHeapSize() / 1024);
}

static void _usb(void) {

    report("-- USB");

    t_status status = svc_usb_audio_start(USB_AUDIO_LATENCY_DEFAULT);

    report_check(status == SUCCESS, "PHY %s",
                 status == SUCCESS ? "has clock" : "without clock");

    svc_usb_audio_status(&g_usb);
    delay_start(&g_watch, 1000000);
}

/// Services of the kernel, and nothing else.
static void _run(uint32_t ms) {

    t_delay_state time;

    delay_start(&time, ms * 1000);

    while (!delay_us(&time)) {
        svc_dsp_task();
        svc_background_task();
        arm_wfi(); // There is one interrupt each ms.
    }
}

/// Counts of the timer for a loop of known cycles.
static uint32_t __attribute__((noinline)) _spin(uint32_t loops) {

    uint32_t start = delay_get_current_count();

    asm volatile("1:\n\t"
                 "subs %0, %0, #1\n\t"
                 "bne 1b"
                 : "+r"(loops)
                 :
                 : "cc");

    return delay_get_elapsed_cycles(&start);
}

/// Bytes per microsecond, the same as MB/s.
static uint32_t _speed(uint32_t bytes, uint32_t counts) {

    return counts ? (uint64_t)bytes * COUNTS_PER_US / counts : 0;
}

static uint32_t _divider(uint32_t value) {

    return value & 0x8000 ? (value & 31) + 1 : 1;
}

static uint32_t _random(uint32_t x) {

    x ^= x << 13;
    x ^= x >> 17;

    return x ^ x << 5;
}

static void _fill(uint32_t *buffer, uint32_t length, uint32_t seed) {

    for (uint32_t i = 0; i < length / 4; i++) {
        seed = _random(seed);
        buffer[i] = seed;
    }
}

/// Words which are not what `_fill` wrote.
static uint32_t _compare(const uint32_t *buffer, uint32_t length,
                         uint32_t seed) {

    uint32_t errors = 0;

    for (uint32_t i = 0; i < length / 4; i++) {
        seed = _random(seed);
        errors += buffer[i] != seed;
    }

    return errors;
}

static void _read_all(const void *src, uint32_t length) {

    uint32_t blocks = length / 32;

    asm volatile("1:\n\t"
                 "ldmia %0!, {r3-r6}\n\t"
                 "ldmia %0!, {r3-r6}\n\t"
                 "subs %1, %1, #1\n\t"
                 "bne 1b"
                 : "+r"(src), "+r"(blocks)
                 :
                 : "r3", "r4", "r5", "r6", "cc", "memory");
}

static void _write_all(void *dest, uint32_t length) {

    uint32_t blocks = length / 32;

    asm volatile("1:\n\t"
                 "stmia %0!, {r3-r6}\n\t"
                 "stmia %0!, {r3-r6}\n\t"
                 "subs %1, %1, #1\n\t"
                 "bne 1b"
                 : "+r"(dest), "+r"(blocks)
                 :
                 : "r3", "r4", "r5", "r6", "cc", "memory");
}

static void _speeds(const char *name, void *a, void *b, uint32_t length) {

    const uint32_t passes = 0x100000 / length;
    uint32_t counts[3] = {0};

    for (uint32_t i = 0; i < passes; i++) {

        uint32_t start = delay_get_current_count();

        _read_all(a, length);
        counts[0] += delay_get_elapsed_cycles(&start);
        _write_all(b, length);
        counts[1] += delay_get_elapsed_cycles(&start);
        arm_copy_blocks(b, a, length / 32);
        counts[2] += delay_get_elapsed_cycles(&start);
    }

    report("%-5s rd %lu MB/s", name, _speed(passes * length, counts[0]));
    report("%-5s wr %lu MB/s", name, _speed(passes * length, counts[1]));
    report("%-5s cp %lu MB/s", name, _speed(passes * length, counts[2]));
}

static void _copied(void *context, t_status status) {

    g_copied = status == SUCCESS;
}

static void _profile(uint32_t period, uint32_t cycles) {

    g_period = period;
    g_cycles = cycles;
    g_answers++;
}

/// Wait for a new block of audio. Returns its number.
static uint16_t _blocks(void) {

    // Aligned to 4, and one burst.
    static t_audio_link_status status;

    t_delay_state timeout;
    uint16_t before = 0;
    bool known = false;

    delay_start(&timeout, 10000);

    do {
        if (svc_ipc_read(svc_dsp_audio_link(), &status, sizeof(status)) !=
            SUCCESS) {
            break;
        }

        if (known && status.blocks != before) {
            break;
        }
        before = status.blocks;
        known = true;

    } while (!delay_us(&timeout));

    return status.blocks;
}

static void _switch_task(void *parameters) {

    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        g_switches++;
    }
}

/*----- End of file --------------------------------------------------*/
