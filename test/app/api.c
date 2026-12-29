/*
 * Application for tests that run on the emulator.
 *
 * Keeps kernel functions in the image, so they can be called by name.
 */

#include <stdbool.h>
#include <stdint.h>

#include "freetribe.h"

#include "dev_dsp.h"
#include "dev_dsp_host.h"
#include "dev_flash.h"
#include "per_edma.h"
#include "svc_audio_link.h"
#include "svc_clock.h"
#include "svc_delay.h"
#include "svc_dsp.h"
#include "svc_systick.h"

volatile uint32_t g_copies;
volatile t_status g_copy_status;

static void _copied(void *context, t_status status) {
    g_copies++;
    g_copy_status = status;
}

t_status test_copy(void *dest, const void *src, uint32_t length) {
    return per_edma_copy_start(dest, src, length, _copied, NULL);
}

__attribute__((used)) void *const g_test_api[] = {
    flash_id,         flash_read,        flash_write,         flash_verify,
    flash_erase,      dev_dsp_spi_acquire, dev_dsp_spi_release, clock_init,
    clock_get,        systick_get,       delay_block_us,      delay_us,
    ft_set_module_param, dev_dsp_spi_tx_free,
    per_edma_copy_start, dev_dsp_host_init, dev_dsp_host_ready,
    dev_dsp_host_write, dev_dsp_host_read, dev_dsp_host_errors,
    svc_audio_link_open, svc_audio_link_update, svc_audio_link_enable,
    svc_audio_link_play, svc_audio_link_capture, svc_audio_link_play_level,
    svc_audio_link_underruns, test_copy, svc_dsp_task,
};

uint8_t g_test_buffer[0x80000] __attribute__((aligned(32)));

uint32_t g_app_runs;

t_status app_init(void) {
    // Table must be read or it is dropped by whole program optimisation.
    asm volatile("" : : "r"(g_test_api), "r"(g_test_buffer));
    return SUCCESS;
}

void app_run(void) { g_app_runs++; }
