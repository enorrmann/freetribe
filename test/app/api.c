/*
 * Application for tests that run on the emulator.
 *
 * Keeps kernel functions in the image, so they can be called by name.
 */

#include <stdbool.h>
#include <stdint.h>

#include "freetribe.h"

#include "dev_dsp.h"
#include "dev_flash.h"
#include "svc_clock.h"
#include "svc_delay.h"
#include "svc_systick.h"

__attribute__((used)) void *const g_test_api[] = {
    flash_id,         flash_read,        flash_write,         flash_verify,
    flash_erase,      dev_dsp_spi_acquire, dev_dsp_spi_release, clock_init,
    clock_get,        systick_get,       delay_block_us,      delay_us,
    ft_set_module_param, dev_dsp_spi_tx_free,
};

uint8_t g_test_buffer[0x10000] __attribute__((aligned(32)));

uint32_t g_app_runs;

t_status app_init(void) {
    // Table must be read or it is dropped by whole program optimisation.
    asm volatile("" : : "r"(g_test_api), "r"(g_test_buffer));
    return SUCCESS;
}

void app_run(void) { g_app_runs++; }
