/* Runs in the Blackfin simulator, plays the part of the CPU. */

#include <stdio.h>

#include "svc_audio_link.c"

#define CHECK(x)                                                               \
    if (!(x)) {                                                                \
        printf("  dsp      audio_link     FAILED line %d: %s\n", __LINE__, #x);\
        return 1;                                                              \
    }

static fract32 block[DSP_BUFFER_SIZE];

static void fill(int32_t first) {
    int i;
    for (i = 0; i < DSP_BLOCK_SIZE; i++) {
        block[i] = first + i;
        block[DSP_BLOCK_SIZE + i] = -(first + i);
    }
}

int main(void) {

    int n, i;
    uint16_t captured = 0;

    svc_audio_link_init();
    CHECK(svc_audio_link_address() == (uint32_t)&g_status);
    CHECK(g_status.magic == AUDIO_LINK_MAGIC && g_status.frames == 512);

    /* Disabled, block does not change. */
    fill(100);
    svc_audio_link_process(block);
    CHECK(block[3] == 103 && block[19] == -103);
    CHECK(g_status.play_read == 0 && g_status.capture_write == 0);
    CHECK(g_status.blocks == 1 && g_status.underruns == 0);

    /* Long enough for 16 bit counters to wrap. */
    g_control.flags = AUDIO_LINK_PLAY | AUDIO_LINK_CAPTURE;
    for (n = 0; n < 5000; n++) {
        for (i = 0; i < DSP_BLOCK_SIZE; i++) {
            uint16_t at = g_control.play_write + i;
            g_play[at & RING_MASK][0] = 1000000 + 16 * n + i;
            g_play[at & RING_MASK][1] = -5;
        }
        g_control.play_write += DSP_BLOCK_SIZE;
        fill(n);
        svc_audio_link_process(block);
        for (i = 0; i < DSP_BLOCK_SIZE; i++, captured++) {
            CHECK(block[i] == 1000000 + 17 * n + 2 * i);
            CHECK(block[DSP_BLOCK_SIZE + i] == -(n + i) - 5);
            CHECK(g_capture[captured & RING_MASK][0] == n + i);
            CHECK(g_capture[captured & RING_MASK][1] == -(n + i));
        }
        CHECK(g_status.play_read == g_control.play_write);
        CHECK(g_status.capture_write == captured);
    }
    CHECK(g_status.underruns == 0);

    /* Nothing to play, then too much. */
    svc_audio_link_process(block);
    CHECK(g_status.underruns == 1);
    g_control.play_write += AUDIO_LINK_FRAMES + 1;
    svc_audio_link_process(block);
    CHECK(g_status.underruns == 2);

    /* Sum saturates. */
    g_control.play_write = g_status.play_read + DSP_BLOCK_SIZE;
    for (i = 0; i < AUDIO_LINK_FRAMES; i++) {
        g_play[i][0] = 0x7fffffff;
        g_play[i][1] = 0x80000000;
    }
    fill(5);
    svc_audio_link_process(block);
    CHECK(block[0] == 0x7fffffff && block[16] == (fract32)0x80000000);

    printf("  dsp      audio_link     ok\n");
    return 0;
}
