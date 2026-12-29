// Services of the kernel used from several tasks at the same time, while other
// one leaves nothing for the main loop.

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freetribe.h"

#include "FreeRTOS.h"

#include "semphr.h"
#include "task.h"

#include "dev_sd.h"
#include "svc_audio_file.h"
#include "svc_dsp.h"
#include "svc_ipc.h"
#include "svc_storage.h"

#define FILES 2
#define SIZE 9000

static volatile uint32_t g_failed_line, g_turns, g_done;
static volatile bool g_end;
static SemaphoreHandle_t g_finished;

volatile uint32_t g_service_stack_free, g_file_turns;

static void _fail(uint32_t line) {
    if (!g_failed_line) {
        g_failed_line = line;
    }
}

#define EXPECT(x)                                                              \
    do {                                                                       \
        if (!(x)) {                                                            \
            _fail(__LINE__);                                                   \
        }                                                                      \
    } while (0)

// One buffer is aligned to lines of the cache, and the other is not.
static uint8_t g_out[FILES][SIZE + 32] __attribute__((aligned(32)));
static uint8_t g_in[FILES][SIZE + 32] __attribute__((aligned(32)));

static void _transferred(void *context, t_status status) {
    EXPECT(status == SUCCESS);
    xSemaphoreGive(context);
}

// Memory of the DSP, by both ways.
static void _memory(uint32_t id, SemaphoreHandle_t done) {

    uint32_t address = 0x00400000 + id * 0x10000;
    uint32_t *out = (uint32_t *)g_out[id], *in = (uint32_t *)g_in[id];
    t_ipc_request request = {.dsp_address = address, .buffer = in, .length = 8192,
                             .callback = _transferred, .context = done};

    memset(in, 0, SIZE);
    EXPECT(svc_ipc_write(address, out, 8192) == SUCCESS);
    EXPECT(svc_ipc_read(address + 4096, in, 4096) == SUCCESS);
    EXPECT(memcmp(in, out + 1024, 4096) == 0);
    EXPECT(svc_ipc_submit(&request) == SUCCESS);
    EXPECT(xSemaphoreTake(done, 1000) == pdTRUE);
    EXPECT(request.done && memcmp(in, out, 8192) == 0);
}

static void _files(void *p) {

    uint32_t id = (uint32_t)p;
    uint8_t *out = g_out[id] + id, *in = g_in[id] + id;
    char name[] = "FILE0.BIN";
    uint32_t length;

    SemaphoreHandle_t done = xSemaphoreCreateBinary();

    name[4] += id;

    for (uint32_t turn = 0; !g_end; turn++) {

        uint32_t size = 100 + (turn * 2777 + id * 1000) % (SIZE - 100);

        for (uint32_t i = 0; i < SIZE; i++) {
            out[i] = i * 7 + turn + id * 31 + (i >> 8);
        }
        memset(in, 0, SIZE);

        EXPECT(svc_storage_save(name, out, size) == SUCCESS);
        EXPECT(svc_storage_size(name) == size);
        EXPECT(svc_storage_load(name, in, SIZE, &length) == SUCCESS);
        EXPECT(length == size && memcmp(in, out, size) == 0);

        // Last blocks of the card, not used by files. Not aligned.
        t_sd_info info;
        dev_sd_info(&info);
        uint32_t block = info.blocks - 24 + id * 8;
        EXPECT(dev_sd_write(block, out + 1, 6) == SUCCESS);
        EXPECT(dev_sd_read(block, in + 1, 6) == SUCCESS);
        EXPECT(memcmp(in + 1, out + 1, 6 * SD_BLOCK_SIZE) == 0);

        _memory(id, done);

        ft_set_module_param(id, turn & 0xffff, turn * 0x01010101 + id);
        g_turns++;
    }

    vSemaphoreDelete(done);
    xSemaphoreGive(g_finished);
    vTaskDelete(NULL);
}

static void _hog(void *p) {
    while (!g_end) {
        g_done++;
    }
    xSemaphoreGive(g_finished);
    vTaskDelete(NULL);
}

uint32_t rtos_files(const char *play, const char *record, uint32_t ms) {

    vTaskStartScheduler();

    g_finished = xSemaphoreCreateCounting(FILES + 1, 0);
    vTaskPrioritySet(NULL, 6);

    if (svc_audio_file_record(record, 24, 20) != SUCCESS ||
        svc_audio_file_play(play) != SUCCESS) {
        return __LINE__;
    }

    // Main loop reads the answer of the DSP which opens the link.
    while (svc_audio_file_record_state() == AUDIO_FILE_STARTING) {
        svc_dsp_task();
        vTaskDelay(1);
    }

    for (uint32_t i = 0; i < FILES; i++) {
        xTaskCreate(_files, "files", 1024, (void *)i, 2 + i, NULL);
    }
    xTaskCreate(_hog, "hog", 256, NULL, 1, NULL);

    // Main loop does not run until this ends.
    vTaskDelay(ms / 2);
    svc_audio_file_play_stop();

    if (svc_audio_file_play(play) != SUCCESS) {
        return __LINE__;
    }
    vTaskDelay(ms / 2);

    g_end = true;
    for (uint32_t i = 0; i < FILES + 1; i++) {
        if (xSemaphoreTake(g_finished, 3000) != pdTRUE) {
            return __LINE__;
        }
    }

    if (svc_audio_file_play_state() != AUDIO_FILE_RUNNING ||
        svc_audio_file_record_state() != AUDIO_FILE_RUNNING) {
        return __LINE__;
    }

    svc_audio_file_play_stop();
    if (svc_audio_file_record_stop() != SUCCESS) {
        return __LINE__;
    }

    g_service_stack_free =
        uxTaskGetStackHighWaterMark(xTaskGetHandle("services"));
    g_file_turns = g_turns;

    vTaskPrioritySet(NULL, 0);
    vTaskDelay(2);
    vSemaphoreDelete(g_finished);

    return g_failed_line ? g_failed_line : g_done ? 0 : __LINE__;
}
