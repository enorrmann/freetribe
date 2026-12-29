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
 * @file    dev_sd.c
 *
 * @brief   SD card, 4 bit bus.
 *
 * Factory firmware runs the bus at 12.5 MHz. This driver uses 37.5 MHz if the
 * card has high speed mode, 25 MHz if not, and goes down one step each time
 * that an error in the bus persists.
 *
 * Transfers wait in a queue. Interrupts take them from start to end and begin
 * the next one, so nobody has to wait for the card. Only errors, which are
 * rare, are left for `dev_sd_task`.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ft_arm.h"

#include "per_gpio.h"
#include "per_mmcsd.h"

#include "knl_sched.h"

#include "dev_sd.h"

#include "svc_delay.h"
#include "svc_systick.h"

/*----- Macros -------------------------------------------------------*/

#define SD_GO_IDLE 0
#define SD_ALL_SEND_CID 2
#define SD_SEND_RELATIVE_ADDR 3
#define SD_SWITCH_FUNCTION 6
#define SD_SELECT 7
#define SD_SEND_IF_COND 8
#define SD_SEND_CSD 9
#define SD_STOP 12
#define SD_SEND_STATUS 13
#define SD_SET_BLOCK_LENGTH 16
#define SD_READ_SINGLE 17
#define SD_READ_MULTIPLE 18
#define SD_WRITE_SINGLE 24
#define SD_WRITE_MULTIPLE 25
#define SD_APP_COMMAND 55

#define SD_APP_SET_BUS_WIDTH 6
#define SD_APP_SET_ERASE_COUNT 23
#define SD_APP_SEND_OP_COND 41

// 2.7 to 3.6 V, and a pattern which the card must return.
#define SD_IF_COND 0x1aa

#define SD_OCR_VOLTAGE 0x00ff8000
#define SD_OCR_HIGH_CAPACITY (1u << 30)
#define SD_OCR_READY (1u << 31)

// Function group 1 to 1 (high speed), the others do not change.
#define SD_SWITCH_CHECK 0x00fffff1
#define SD_SWITCH_SET 0x80fffff1
#define SD_SWITCH_LENGTH 64

// Card status, R1 response.
#define SD_STATUS_ERRORS 0xfdf90008
#define SD_STATUS_READY (1 << 8)
#define SD_STATUS_STATE(s) (((s) >> 9) & 0xf)
#define SD_STATE_TRANSFER 4

#define SD_IDENTIFY_FREQ 400000

#define SD_POWER_UP_MS 1000

// SD allows 250 ms for a write, and 500 ms for the last one.
#define SD_BUSY_TIMEOUT_US 750000

// Without any interrupt in this time, something is wrong.
#define SD_STALL_TIMEOUT_US 1000000

#define SD_ATTEMPTS 3

// Buffer for callers which are not aligned to cache lines.
#define SD_BOUNCE_BLOCKS 8

/*----- Typedefs -----------------------------------------------------*/

typedef enum {
    STATE_IDLE,
    STATE_ERASE_APP,   // Announcing the next command.
    STATE_ERASE_COUNT, // Telling how many blocks will be written.
    STATE_DATA,
    STATE_STOP,
    STATE_CHECK, // Asking if it finished writing.
    STATE_BUSY,  // It did not. Asked again from task.
    STATE_ERROR, // Repeated from task.
} t_sd_state;

/*----- Static variable definitions ----------------------------------*/

// Fastest first. The last one is used by factory firmware.
static const uint32_t g_speeds[] = {37500000, 25000000, 12500000};

#define SD_SPEEDS (sizeof(g_speeds) / sizeof(g_speeds[0]))
#define SD_SPEED_DEFAULT 1

static uint8_t g_bounce[SD_BOUNCE_BLOCKS * SD_BLOCK_SIZE]
    __attribute__((aligned(32)));

static t_sd_info g_info;

static uint32_t g_rca;
static uint32_t g_speed;
static volatile bool g_ready = false;

static volatile t_sd_state g_state = STATE_IDLE;

// Queue. The first one is in progress, unless state is idle.
static t_sd_request *volatile g_head = NULL;
static t_sd_request *g_tail = NULL;

static uint32_t g_attempts;

// Card only finishes a write after it is told to stop.
static bool g_early_stop;

// More than one task can use the card.
static t_knl_lock g_lock;
static t_knl_lock g_bounce_lock;

// Last errors, in a circle.
static t_sd_error g_errors[SD_ERRORS];
static uint32_t g_error_count = 0;

// Card status in the last answer, 0 if there was none.
static uint32_t g_card_status;

// Changes with each step, to know if it is stuck.
static volatile uint32_t g_steps;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static t_status _init(void);
static void _task(void);
static void _wake(void *event, t_status status);
static t_mmcsd_status _app_command(uint8_t index, uint32_t argument,
                                   t_mmcsd_response type, uint32_t *response);
static t_status _identify(void);
static uint32_t _capacity(const uint32_t *csd);
static void _high_speed(void);
static t_status _wait_transfer_state(void);
static t_status _transfer(uint32_t block, void *buffer, uint32_t count,
                          bool write);
static t_status _transfer_parts(uint32_t block, uint8_t *p, uint32_t count,
                                bool write, bool direct);
static void _start_next(void);
static void _start_request(void);
static void _start_data(void);
static void _step(t_mmcsd_status result);
static void _finish(t_status status);
static void _recover(void);
static void _note(void);
static void _fail_all(void);
static t_mmcsd_status _switch_function(uint32_t argument);
static void _slow_down(void);

/*----- Extern function implementations ------------------------------*/

t_status dev_sd_init(void) {

    knl_lock(&g_lock);
    t_status status = _init();
    knl_unlock(&g_lock);

    return status;
}

static t_status _init(void) {

    g_ready = false;

    // Requests for the previous card.
    if (g_head != NULL) {
        per_mmcsd_abort();
        _fail_all();
    }

    memset(&g_info, 0, sizeof(g_info));
    g_early_stop = false;

    per_mmcsd_init();
    per_mmcsd_set_width(false);
    per_mmcsd_set_clock(SD_IDENTIFY_FREQ);

    // Supply must be stable for 1 ms before the first command.
    delay_block_ms(2);

    if (_identify() != SUCCESS) {
        _note();
        return ERROR;
    }

    g_speed = SD_SPEED_DEFAULT;
    g_info.clock = per_mmcsd_set_clock(g_speeds[g_speed]);

    if (_app_command(SD_APP_SET_BUS_WIDTH, 2, MMCSD_RESPONSE_R1, NULL) !=
        MMCSD_OK) {
        _note();
        return ERROR;
    }
    per_mmcsd_set_width(true);

    // Has no effect on high capacity cards.
    if (per_mmcsd_command(SD_SET_BLOCK_LENGTH, SD_BLOCK_SIZE, MMCSD_RESPONSE_R1,
                          NULL) != MMCSD_OK) {
        _note();
        return ERROR;
    }

    _high_speed();

    g_ready = true;

    return SUCCESS;
}

bool dev_sd_ready(void) { return g_ready; }

// Both are high if there is no card.
bool dev_sd_inserted(void) { return !per_gpio_get(4, 1); }

bool dev_sd_protected(void) { return per_gpio_get(4, 0); }

t_status dev_sd_read(uint32_t block, void *buffer, uint32_t count) {

    return _transfer(block, buffer, count, false);
}

t_status dev_sd_write(uint32_t block, const void *buffer, uint32_t count) {

    // Buffer is only read if `write` is true.
    return _transfer(block, (void *)buffer, count, true);
}

t_status dev_sd_submit(t_sd_request *request) {

    uint32_t mask = request->write ? 3 : ARM_CACHE_LINE - 1;

    if (!g_ready || request->count == 0 ||
        request->count > SD_REQUEST_BLOCKS ||
        request->count > g_info.blocks ||
        request->block > g_info.blocks - request->count ||
        (uintptr_t)request->buffer & mask) {

        return ERROR;
    }

    if (!request->coherent) {

        // Here and not when it starts, which is usually in an interrupt.
        uint32_t length = request->count * SD_BLOCK_SIZE;

        if (request->write) {
            arm_dcache_clean(request->buffer, length);
        } else {
            arm_dcache_clean_inv(request->buffer, length);
        }
    }

    request->next = NULL;
    request->status = WARNING;
    request->done = false;

    uint32_t state = arm_irq_save();

    if (g_head == NULL) {
        g_head = request;
    } else {
        g_tail->next = request;
    }
    g_tail = request;

    arm_irq_restore(state);

    _start_next();

    return SUCCESS;
}

void dev_sd_task(void) {

    if (g_state != STATE_IDLE) {
        knl_lock(&g_lock);
        _task();
        knl_unlock(&g_lock);
    }
}

static void _task(void) {

    static t_delay_state timeout;
    static uint32_t steps;

    if (g_state == STATE_IDLE) {
        return; // It finished while we waited for our turn.
    }

    per_mmcsd_poll();

    if (steps != g_steps) {
        steps = g_steps;
        delay_start(&timeout, SD_STALL_TIMEOUT_US);

    } else if (delay_us(&timeout)) {

        uint32_t state = arm_irq_save();

        // Not if it has moved in the meantime.
        if (steps == g_steps && g_state != STATE_IDLE) {

            if (g_state == STATE_DATA && g_head->write &&
                per_mmcsd_data_sent()) {
                // Known behaviour of some cards (TRM 20.2.9.7.8).
                g_early_stop = true;
            }

            // Not aborted here, or nobody would know what happened.
            g_state = STATE_ERROR;
        }

        arm_irq_restore(state);
    }

    switch (g_state) {

    case STATE_BUSY:
        g_state = STATE_CHECK;
        per_mmcsd_command_start(SD_SEND_STATUS, g_rca << 16, MMCSD_RESPONSE_R1,
                                _step);
        break;

    case STATE_ERROR:
        _recover();
        break;

    default:
        break;
    }
}

t_status dev_sd_sync(void) {

    // Nothing to wait for. Writes only return after the card has confirmed
    // that it finished, and those of others are not our concern.
    return g_ready ? SUCCESS : ERROR;
}

void dev_sd_info(t_sd_info *info) { *info = g_info; }

uint32_t dev_sd_error_count(void) { return g_error_count; }

void dev_sd_error(uint32_t index, t_sd_error *error) {

    *error = g_errors[index % SD_ERRORS];
}

/*----- Static function implementations ------------------------------*/

static t_mmcsd_status _app_command(uint8_t index, uint32_t argument,
                                   t_mmcsd_response type, uint32_t *response) {

    t_mmcsd_status result = per_mmcsd_command(SD_APP_COMMAND, g_rca << 16,
                                              MMCSD_RESPONSE_R1, NULL);

    if (result == MMCSD_OK) {
        result = per_mmcsd_command(index, argument, type, response);
    }

    return result;
}

/// From power on to transfer state.
static t_status _identify(void) {

    uint32_t response[4];
    uint32_t operating = SD_OCR_VOLTAGE;
    t_delay_state timeout;

    g_rca = 0;

    per_mmcsd_wake();
    per_mmcsd_command(SD_GO_IDLE, 0, MMCSD_RESPONSE_NONE, NULL);

    // Cards older than version 2 do not answer, and are never high capacity.
    if (per_mmcsd_command(SD_SEND_IF_COND, SD_IF_COND, MMCSD_RESPONSE_R1,
                          response) == MMCSD_OK) {

        if ((response[0] & 0xfff) != SD_IF_COND) {
            return ERROR;
        }
        operating |= SD_OCR_HIGH_CAPACITY;
    }

    // Card is busy until it finishes its own power up.
    delay_start(&timeout, SD_POWER_UP_MS * 1000);

    do {
        if (delay_us(&timeout) ||
            _app_command(SD_APP_SEND_OP_COND, operating, MMCSD_RESPONSE_R3,
                         response) != MMCSD_OK) {
            return ERROR;
        }
        knl_wait(NULL, 1);
    } while (!(response[0] & SD_OCR_READY));

    g_info.high_capacity = response[0] & SD_OCR_HIGH_CAPACITY;

    if (per_mmcsd_command(SD_ALL_SEND_CID, 0, MMCSD_RESPONSE_R2, response) !=
        MMCSD_OK) {
        return ERROR;
    }

    if (per_mmcsd_command(SD_SEND_RELATIVE_ADDR, 0, MMCSD_RESPONSE_R1,
                          response) != MMCSD_OK) {
        return ERROR;
    }
    g_rca = response[0] >> 16;

    if (per_mmcsd_command(SD_SEND_CSD, g_rca << 16, MMCSD_RESPONSE_R2,
                          response) != MMCSD_OK) {
        return ERROR;
    }
    g_info.blocks = _capacity(response);

    if (g_info.blocks == 0 ||
        per_mmcsd_command(SD_SELECT, g_rca << 16, MMCSD_RESPONSE_R1B, NULL) !=
            MMCSD_OK) {
        return ERROR;
    }

    return SUCCESS;
}

/// Number of blocks from CSD register, most significant word first.
static uint32_t _capacity(const uint32_t *csd) {

    uint32_t version = csd[0] >> 30;

    if (version == 1) {
        // C_SIZE, bits 69 to 48. Units of 512 KB.
        uint32_t size = (csd[1] & 0x3f) << 16 | csd[2] >> 16;

        // Largest SDXC card has 2^32 blocks, which does not fit.
        return size >= 0x3fffff ? 0xffffffff : (size + 1) << 10;
    }

    if (version == 0) {
        // READ_BL_LEN bits 83 to 80, C_SIZE 73 to 62, C_SIZE_MULT 49 to 47.
        uint32_t length = (csd[1] >> 16) & 0xf;
        uint32_t size = (csd[1] & 0x3ff) << 2 | csd[2] >> 30;
        uint32_t multiplier = (csd[2] >> 15) & 0x7;

        if (length < 9 || length > 11) {
            return 0;
        }
        return (size + 1) << (multiplier + 2 + length - 9);
    }

    return 0;
}

/// Ask for high speed mode. Keeps the default speed if anything is not right.
static void _high_speed(void) {

    // Answer is 512 bits, most significant byte first.
    //  Bit 401, byte 13:           group 1 supports function 1.
    //  Bits 379 to 376, byte 16:   function which group 1 changed to.

    if (_switch_function(SD_SWITCH_CHECK) != MMCSD_OK) {
        // Cards of version 1.0 do not have this command.
        _wait_transfer_state();
        return;
    }

    if (!(g_bounce[13] & 0x02) || (g_bounce[16] & 0x0f) != 1) {
        return;
    }

    if (_switch_function(SD_SWITCH_SET) != MMCSD_OK ||
        (g_bounce[16] & 0x0f) != 1) {

        _wait_transfer_state();
        return;
    }

    // Card changes within 8 clock cycles after the answer.
    delay_block_us(10);

    g_info.high_speed = true;
    g_speed = 0;
    g_info.clock = per_mmcsd_set_clock(g_speeds[g_speed]);
}

static t_mmcsd_status _switch_function(uint32_t argument) {

    t_mmcsd_data data = {
        .index = SD_SWITCH_FUNCTION,
        .argument = argument,
        .buffer = g_bounce,
        .block_size = SD_SWITCH_LENGTH,
        .blocks = 1,
    };

    return per_mmcsd_data(&data);
}

/// Wait until card finishes writing and accepts data again.
static t_status _wait_transfer_state(void) {

    t_delay_state timeout;
    uint32_t status;

    g_card_status = 0;

    delay_start(&timeout, SD_BUSY_TIMEOUT_US);

    while (!delay_us(&timeout)) {

        if (per_mmcsd_command(SD_SEND_STATUS, g_rca << 16, MMCSD_RESPONSE_R1,
                              &status) == MMCSD_OK) {

            // Errors are only in the first answer.
            g_card_status |= status;

            if (status & SD_STATUS_READY &&
                SD_STATUS_STATE(status) == SD_STATE_TRANSFER) {

                return SUCCESS;
            }
        }
        knl_wait(NULL, 1);
    }

    return ERROR;
}

/// Use the queue and wait. Others can have their turn between parts.
static t_status _transfer(uint32_t block, void *buffer, uint32_t count,
                          bool write) {

    if (!g_ready || count > g_info.blocks || block > g_info.blocks - count) {
        return ERROR;
    }

    if (((uintptr_t)buffer & (write ? 3 : ARM_CACHE_LINE - 1)) == 0) {
        return _transfer_parts(block, buffer, count, write, true);
    }

    knl_lock(&g_bounce_lock);
    t_status status = _transfer_parts(block, buffer, count, write, false);
    knl_unlock(&g_bounce_lock);

    return status;
}

static t_status _transfer_parts(uint32_t block, uint8_t *p, uint32_t count,
                                bool write, bool direct) {

    t_knl_event finished = {0};
    uint32_t limit = direct ? SD_REQUEST_BLOCKS : SD_BOUNCE_BLOCKS;

    while (count) {

        uint32_t part = count < limit ? count : limit;
        uint32_t length = part * SD_BLOCK_SIZE;

        if (!direct && write) {
            memcpy(g_bounce, p, length);
        }

        t_sd_request request = {
            .block = block,
            .buffer = direct ? p : g_bounce,
            .count = part,
            .write = write,
            .callback = _wake,
            .context = &finished,
        };

        if (dev_sd_submit(&request) != SUCCESS) {
            return ERROR;
        }

        // Card may need attention, so it is not enough to wait for the end.
        while (dev_sd_task(), !request.done) {
            knl_wait(&finished, 1);
        }

        if (request.status != SUCCESS) {
            return ERROR;
        }

        if (!direct && !write) {
            memcpy(p, g_bounce, length);
        }

        p += length;
        block += part;
        count -= part;
    }

    return SUCCESS;
}

static void _wake(void *event, t_status status) { knl_set(event); }

/// Start the first request if there is one and nothing is in progress.
static void _start_next(void) {

    uint32_t state = arm_irq_save();

    if (g_ready && g_state == STATE_IDLE && g_head != NULL) {
        g_attempts = 0;
        _start_request();
    }

    arm_irq_restore(state);
}

static void _start_request(void) {

    g_steps++;

    if (g_head->write && g_head->count > 1) {
        // Lets the card erase all blocks at once. Only a hint.
        g_state = STATE_ERASE_APP;
        per_mmcsd_command_start(SD_APP_COMMAND, g_rca << 16, MMCSD_RESPONSE_R1,
                                _step);
    } else {
        _start_data();
    }
}

static void _start_data(void) {

    static const uint8_t commands[2][2] = {
        {SD_READ_SINGLE, SD_READ_MULTIPLE},
        {SD_WRITE_SINGLE, SD_WRITE_MULTIPLE},
    };

    const t_sd_request *request = g_head;
    bool multiple = request->count > 1;

    t_mmcsd_data data = {
        .index = commands[request->write][multiple],
        // Older cards are addressed in bytes.
        .argument = g_info.high_capacity ? request->block
                                         : request->block * SD_BLOCK_SIZE,
        .buffer = request->buffer,
        .block_size = SD_BLOCK_SIZE,
        .blocks = request->count,
        .write = request->write,
        .coherent = true, // Done when it was submitted.
        .early_stop = g_early_stop && request->write && multiple,
    };

    g_state = STATE_DATA;

    if (per_mmcsd_data_start(&data, _step) != SUCCESS) {
        g_state = STATE_ERROR;
    }
}

/// A command has finished. Called from interrupt, or from `dev_sd_task`.
static void _step(t_mmcsd_status result) {

    const t_sd_request *request = g_head;

    if (g_state != STATE_CHECK) {
        // Asking many times is not progress.
        g_steps++;
    }

    switch (g_state) {

    case STATE_ERASE_APP:
        if (result == MMCSD_OK) {
            g_state = STATE_ERASE_COUNT;
            per_mmcsd_command_start(SD_APP_SET_ERASE_COUNT, request->count,
                                    MMCSD_RESPONSE_R1, _step);
            return;
        }
        // Not essential. If the card is gone, next command fails too.
        _start_data();
        return;

    case STATE_ERASE_COUNT:
        _start_data();
        return;

    case STATE_DATA:
        if (result != MMCSD_OK) {
            break;
        }
        if (request->count > 1) {
            g_state = STATE_STOP;
            per_mmcsd_command_start(
                SD_STOP, 0,
                request->write ? MMCSD_RESPONSE_R1B : MMCSD_RESPONSE_R1, _step);
            return;
        }
        // Fall through.

    case STATE_STOP:
        if (result != MMCSD_OK) {
            break;
        }
        if (!request->write) {
            _finish(SUCCESS);
            return;
        }
        // Card says here if there were errors after the last block.
        g_state = STATE_CHECK;
        per_mmcsd_command_start(SD_SEND_STATUS, g_rca << 16, MMCSD_RESPONSE_R1,
                                _step);
        return;

    case STATE_CHECK: {

        uint32_t status = per_mmcsd_response();

        if (result != MMCSD_OK || status & SD_STATUS_ERRORS) {
            break;
        }
        if (status & SD_STATUS_READY &&
            SD_STATUS_STATE(status) == SD_STATE_TRANSFER) {

            _finish(SUCCESS);
        } else {
            g_state = STATE_BUSY;
        }
        return;
    }

    default:
        break;
    }

    g_state = STATE_ERROR;
}

/// Take first request out of the queue, tell its owner and start the next.
static void _finish(t_status status) {

    uint32_t state = arm_irq_save();

    t_sd_request *request = g_head;
    g_head = request->next;
    g_state = STATE_IDLE;

    // Request, and what the callback uses, can disappear as soon as its owner
    // sees that it is done.
    void (*callback)(void *, t_status) = request->callback;
    void *context = request->context;

    request->status = status;
    request->done = true;

    if (callback != NULL) {
        callback(context, status);
    }

    arm_irq_restore(state);

    _start_next();
}

/// Interrupts do nothing in this state, so it is possible to wait here.
static void _recover(void) {

    _note();

    t_sd_error *error = &g_errors[(g_error_count - 1) % SD_ERRORS];

    per_mmcsd_abort();

    g_info.retries++;

    // Not needed after every error. Ignore the answer.
    per_mmcsd_command(SD_STOP, 0, MMCSD_RESPONSE_R1, NULL);

    uint32_t start = systick_get();
    t_status status = _wait_transfer_state();

    error->answer_ms = systick_get() - start;
    error->card = g_card_status;
    error->inserted = dev_sd_inserted();

    if (status != SUCCESS) {
        // Removed, or needs power up again.
        error->lost = true;
        g_ready = false;
        _fail_all();
        return;
    }

    g_attempts++;

    if (g_attempts >= SD_ATTEMPTS * SD_SPEEDS) {
        _finish(ERROR);
        return;
    }

    if (g_attempts % SD_ATTEMPTS == 0) {
        _slow_down();
    }

    _start_request();
}

/// Remember what went wrong, before anything changes.
static void _note(void) {

    t_mmcsd_details details;

    // Without a card, identification fails as many times as somebody tries.
    // They count as one, or nothing would remain of what happened before.
    bool again = g_head == NULL && g_error_count != 0 &&
                 g_errors[(g_error_count - 1) % SD_ERRORS].count == 0;

    if (!again) {
        g_error_count++;
    }

    t_sd_error *error = &g_errors[(g_error_count - 1) % SD_ERRORS];

    per_mmcsd_details(&details);

    // Queue is empty while the card is identified.
    *error = (t_sd_error){
        .block = g_head != NULL ? g_head->block : 0,
        .count = g_head != NULL ? g_head->count : 0,
        .clock = g_info.clock,
        .events = details.events,
        .left = details.left,
        .command = details.command,
        .inserted = dev_sd_inserted(),
        .lost = g_head == NULL,
    };
}

static void _fail_all(void) {

    // Submit does not add more, card is not ready.
    g_state = STATE_ERROR;

    while (g_head != NULL) {
        _finish(ERROR);
    }

    g_state = STATE_IDLE;
}

static void _slow_down(void) {

    if (g_speed < SD_SPEEDS - 1) {

        g_speed++;
        g_info.slowdowns++;
        g_info.clock = per_mmcsd_set_clock(g_speeds[g_speed]);
    }
}

/*----- End of file --------------------------------------------------*/
