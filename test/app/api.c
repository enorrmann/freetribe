/*
 * Application for tests that run on the emulator.
 *
 * Keeps kernel functions in the image, so they can be called by name.
 */

#include <stdbool.h>
#include <stdint.h>

#include "freetribe.h"

#include "ft_arm.h"

#include "dev_dsp.h"
#include "dev_dsp_host.h"
#include "dev_flash.h"
#include "dev_sd.h"
#include "per_edma.h"
#include "svc_audio_link.h"
#include "svc_clock.h"
#include "svc_delay.h"
#include "svc_ipc.h"
#include "svc_dsp.h"
#include "svc_audio_file.h"
#include "svc_background.h"
#include "svc_storage.h"
#include "svc_stream.h"
#include "svc_systick.h"
#include "svc_usb_audio.h"

// Scheduler, in rtos.c and rtos_random.c.
void vTaskStartScheduler(void);
void rtos_app_init(void);
uint32_t rtos_random(uint32_t seed, uint32_t ticks);
uint32_t rtos_tasks(void), rtos_time(void), rtos_context(void);
uint32_t rtos_mutex(void), rtos_lists(void), rtos_stress(uint32_t ms);
uint32_t rtos_mutex_chain(void), rtos_overflow(void), rtos_sections(void);
uint32_t rtos_cost(void), rtos_load(void);
uint32_t rtos_files(const char *play, const char *record, uint32_t ms);

volatile uint32_t g_copies;
volatile t_status g_copy_status;

static void _copied(void *context, t_status status) {
    g_copies++;
    g_copy_status = status;
}

t_status test_copy(void *dest, const void *src, uint32_t length) {
    return per_edma_copy_start(dest, src, length, _copied, NULL);
}

t_stream g_test_streams[4];
const uint32_t g_test_stream_size = sizeof(t_stream);

t_ipc_request g_test_requests[4];
const uint32_t g_test_request_size = sizeof(t_ipc_request);
volatile uint32_t g_ipc_done, g_ipc_order;

static void _transferred(void *context, t_status status) {

    t_ipc_request *request = context;

    // Which one, and how it ended.
    g_ipc_order = g_ipc_order << 4 | (request - g_test_requests) << 1 | !!status;
    g_ipc_done++;

    if (request->length == 64) {
        request->length = 32;
        svc_ipc_submit(request); // Allowed from here.
    }
}

/// Write `length` bytes from `buffer`, and read them after it.
t_status test_ipc_queue(uint32_t dsp_address, uint8_t *buffer, uint32_t length) {

    g_ipc_done = g_ipc_order = 0;

    for (uint32_t i = 0; i < 4; i++) {
        g_test_requests[i] = (t_ipc_request){
            .dsp_address = dsp_address + (i & 2 ? 0x10000 : 0),
            .buffer = buffer + (i & 1 ? 0x20000 : 0) + (i & 2 ? 0x10000 : 0),
            .length = i == 3 ? 64 : length,
            .write = !(i & 1),
            .callback = _transferred,
            .context = &g_test_requests[i],
        };
        if (svc_ipc_submit(&g_test_requests[i]) != SUCCESS) {
            return ERROR;
        }
    }
    return SUCCESS;
}

/// Services running, and nothing else.
static void test_run(uint32_t ms) {

    t_delay_state time;
    delay_start(&time, ms * 1000);

    while (!delay_us(&time)) {
        svc_dsp_task();
        svc_background_task();
        arm_wfi();
    }
}

__attribute__((used)) void *const g_test_api[] = {
    flash_id,         flash_read,        flash_write,         flash_verify,
    flash_erase,      dev_dsp_spi_acquire, dev_dsp_spi_release, clock_init,
    clock_get,        systick_get,       delay_block_us,      delay_us,
    ft_set_module_param, dev_dsp_spi_tx_free,
    per_edma_copy_start, dev_dsp_host_init, dev_dsp_host_ready,
    dev_dsp_host_write, dev_dsp_host_read, dev_dsp_host_errors,
    svc_audio_link_open, svc_audio_link_update, svc_audio_link_claim,
    svc_audio_link_start, svc_audio_link_release,
    svc_audio_link_play, svc_audio_link_capture, svc_audio_link_play_level,
    svc_audio_link_underruns, test_copy, svc_dsp_task,
    dev_sd_init, dev_sd_read, dev_sd_write, dev_sd_sync, dev_sd_info,
    dev_sd_error_count, dev_sd_error,
    dev_sd_ready,
    svc_storage_mount, svc_storage_ready, svc_storage_size,
    svc_storage_load, svc_storage_save,
    svc_stream_open, svc_stream_create, svc_stream_available, svc_stream_read,
    svc_stream_write, svc_stream_end, svc_stream_failed, svc_stream_close,
    svc_background_add, svc_background_task, dev_sd_task,
    svc_audio_file_play, svc_audio_file_record, svc_audio_file_play_stop,
    svc_audio_file_record_stop, svc_audio_file_play_state,
    svc_audio_file_record_state, svc_audio_file_record_position,
    svc_audio_file_record_lost, test_run,
    svc_ipc_open, svc_ipc_read, svc_ipc_write, svc_ipc_submit, svc_ipc_errors,
    test_ipc_queue, g_test_requests, (void *)&g_test_request_size,
    svc_usb_audio_start, svc_usb_audio_stop, svc_usb_audio_status,
    vTaskStartScheduler, rtos_random, rtos_tasks, rtos_time, rtos_context,
    rtos_mutex, rtos_lists, rtos_stress, rtos_mutex_chain, rtos_overflow,
    rtos_sections, rtos_cost, rtos_load, rtos_files,
    g_test_streams, (void *)&g_test_stream_size,
};

uint8_t g_test_buffer[0x80000] __attribute__((aligned(32)));

uint32_t g_app_runs;

t_status app_init(void) {
    // Table must be read or it is dropped by whole program optimisation.
    asm volatile("" : : "r"(g_test_api), "r"(g_test_buffer));
    rtos_app_init();
    return SUCCESS;
}

void app_run(void) { g_app_runs++; }
