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
 * @file    per_sport.c
 *
 * @brief   Peripheral driver for for BF523 SPORT.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <blackfin.h>
#include <builtins.h>

#include "defBF52x_base.h"
#include "types.h"

#include "knl_profile.h"

#include "per_sport.h"

/*----- Macros -------------------------------------------------------*/

/// TODO: Add this to defBF52x_base.h and rebuild toolchain.
//
#define DTYPE_SIGX 0x0004 /* SPORTx RCR1 Data Format Sign Extend */

#define SPORT_DMA_X_MOD (DSP_BLOCK_SIZE * DSP_WORD_SIZE)
#define SPORT_DMA_X_COUNT (DSP_CHANNEL_COUNT)
#define SPORT_DMA_Y_MOD (DSP_BLOCK_SIZE)
#define SPORT_DMA_Y_COUNT (-(DSP_BLOCK_SIZE - 1) * DSP_WORD_SIZE)

#define SPORT_RING_LEN 3

// Keep DMA away from the memory bank which holds variables of the module.
#define DMA_BUFFER __attribute__((section(".bss.l1b"), aligned(4)))

/*----- Typedefs -----------------------------------------------------*/

// Large descriptor list mode.
typedef struct t_dma_desc {
    void *next_desc;
    void *start_addr;
    uint16_t config;
    uint16_t x_count;
    uint16_t x_mod;
    uint16_t y_count;
    uint16_t y_mod;

} t_dma_desc;

/*----- Static variable definitions ----------------------------------*/

// SPORT0 DMA transmit buffer
DMA_BUFFER static fract32 g_codec_tx_buffer_a[DSP_CHANNEL_COUNT][DSP_BLOCK_SIZE];
DMA_BUFFER static fract32 g_codec_tx_buffer_b[DSP_CHANNEL_COUNT][DSP_BLOCK_SIZE];
DMA_BUFFER static fract32 g_codec_tx_buffer_c[DSP_CHANNEL_COUNT][DSP_BLOCK_SIZE];

// SPORT0 DMA receive buffer
DMA_BUFFER static fract32 g_codec_rx_buffer_a[DSP_CHANNEL_COUNT][DSP_BLOCK_SIZE];
DMA_BUFFER static fract32 g_codec_rx_buffer_b[DSP_CHANNEL_COUNT][DSP_BLOCK_SIZE];
DMA_BUFFER static fract32 g_codec_rx_buffer_c[DSP_CHANNEL_COUNT][DSP_BLOCK_SIZE];

static volatile bool g_sport0_block_received = false;
static volatile bool g_processing = false;

// Buffers which module may use until next interrupt.
static fract32 *volatile g_rx_ready = g_codec_rx_buffer_a[0];
static fract32 *volatile g_tx_ready = g_codec_tx_buffer_c[0];

// Position in ring of receive buffers.
static uint32_t g_rx_index;

static volatile t_sport_stats g_stats;

static t_dma_desc g_sport0_rx_dma_a;
static t_dma_desc g_sport0_rx_dma_b;
static t_dma_desc g_sport0_rx_dma_c;

static t_dma_desc g_sport0_tx_dma_a;
static t_dma_desc g_sport0_tx_dma_b;
static t_dma_desc g_sport0_tx_dma_c;

static uint32_t g_last_interrupt;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static void _dma_desc_init(void);
static void _sport0_isr(void) __attribute__((interrupt_handler));

/*----- Extern function implementations ------------------------------*/

void sport0_init(void) {

    // Startup code does not clear this section.
    memset(g_codec_tx_buffer_a, 0, sizeof(g_codec_tx_buffer_a));
    memset(g_codec_tx_buffer_b, 0, sizeof(g_codec_tx_buffer_b));
    memset(g_codec_tx_buffer_c, 0, sizeof(g_codec_tx_buffer_c));
    memset(g_codec_rx_buffer_a, 0, sizeof(g_codec_rx_buffer_a));
    memset(g_codec_rx_buffer_b, 0, sizeof(g_codec_rx_buffer_b));
    memset(g_codec_rx_buffer_c, 0, sizeof(g_codec_rx_buffer_c));

    _dma_desc_init();

    // Configure SPORT0 Rx.
    // Clock Falling Edge, Receive Frame Sync, Data Format Sign Extend.
    *pSPORT0_RCR1 = RCKFE | RFSR | DTYPE_SIGX;
    // Rx Stereo Frame Sync Enable, Rx Word Length 32 bit.
    *pSPORT0_RCR2 = RSFSE | SLEN(0x1f); // RXSE;

    // Configure SPORT0 Tx.
    *pSPORT0_TCR1 = TCKFE | TFSR;
    *pSPORT0_TCR2 = TSFSE | SLEN(0x1f); // TXSE ;
    ssync();

    // SPORT0 Rx DMA.
    *pDMA3_PERIPHERAL_MAP = PMAP_SPORT0RX;

    // Linked descriptor mode.
    *pDMA3_NEXT_DESC_PTR = &g_sport0_rx_dma_a;
    *pDMA3_CONFIG = FLOW_LARGE | WDSIZE_32 | NDSIZE_9 | WNR | DMA2D;
    ssync();

    // SPORT0 Tx DMA.
    *pDMA4_PERIPHERAL_MAP = PMAP_SPORT0TX;

    // Linked descriptor mode.
    *pDMA4_NEXT_DESC_PTR = &g_sport0_tx_dma_a;
    *pDMA4_CONFIG = FLOW_LARGE | WDSIZE_32 | NDSIZE_9 | DMA2D;
    ssync();

    // SPORT0 Rx DMA3 interrupt IVG9.
    *pSIC_IAR2 |= P16_IVG(9);
    ssync();

    // Set SPORT0 Rx interrupt vector.
    *pEVT9 = _sport0_isr;
    ssync();

    // Enable SPORT0 Rx interrupt.
    *pSIC_IMASK0 |= IRQ_DMA3;
    ssync();

    uint32_t imask;
    // unmask in the core event processor
    asm volatile("cli %0; bitset(%0, 9); sti %0; csync;" : "=d"(imask));
    ssync();

    // Enable SPORT0 Rx DMA.
    *pDMA3_CONFIG |= DMAEN;
    ssync();

    // Enable SPORT0 Tx DMA.
    *pDMA4_CONFIG |= DMAEN;
    ssync();

    // Enable SPORT0 Rx.
    *pSPORT0_RCR1 |= RSPEN;
    ssync();

    // Enable SPORT0 Tx.
    *pSPORT0_TCR1 |= TSPEN;
    ssync();
}

/// Most recent block received from codec.
fract32 *sport0_get_rx_buffer(void) { return g_rx_ready; }

/// Next block to be sent to codec. One block of time remains to fill it.
fract32 *sport0_get_tx_buffer(void) { return g_tx_ready; }

bool sport0_block_received(void) { return g_sport0_block_received; }

bool sport0_overrun(void) { return g_stats.overruns != 0; }

/// Call before processing, so that we notice blocks which arrive meanwhile.
void sport0_block_start(void) {

    g_processing = true;
    g_sport0_block_received = false;
}

void sport0_block_processed(void) { g_processing = false; }

/// Cycles between the last two blocks.
uint64_t sport0_period(void) { return g_stats.period; }

void sport0_get_stats(t_sport_stats *stats) {

    uint32_t imask;

    asm volatile("cli %0;" : "=d"(imask));
    *stats = g_stats;
    asm volatile("sti %0;" : : "d"(imask));
}

void sport0_reset_stats(void) {

    uint32_t imask;

    asm volatile("cli %0;" : "=d"(imask));
    g_stats.blocks = 0;
    g_stats.overruns = 0;
    g_stats.slips = 0;
    g_stats.period_min = 0xffffffff;
    g_stats.period_max = 0;
    asm volatile("sti %0;" : : "d"(imask));
}

/*----- Static function implementations ------------------------------*/

__attribute__((interrupt_handler)) static void _sport0_isr(void) {

    // Indexed by position in ring.
    static fract32 *const rx_ring[SPORT_RING_LEN] = {
        g_codec_rx_buffer_a[0], g_codec_rx_buffer_b[0], g_codec_rx_buffer_c[0]};

    uint32_t now = (uint32_t)cycles();
    uint32_t period = now - g_last_interrupt;

    g_last_interrupt = now;

    // Clear interrupt status.
    *pDMA3_IRQ_STATUS = DMA_DONE;

    // DMA is still at the buffer which just completed, or has moved to the
    // one after. Any other address means that an interrupt was lost.
    uint32_t index = g_rx_index;

    if (*pDMA3_START_ADDR == (void *)rx_ring[(index + 2) % SPORT_RING_LEN]) {
        index = (index + 1) % SPORT_RING_LEN;
        g_stats.slips++;
    }

    g_rx_ready = rx_ring[index];
    g_rx_index = (index + 1) % SPORT_RING_LEN;

    // Tx DMA is ahead by the length of its FIFO,
    // so it has already moved to the block now being played.
    g_tx_ready = ((t_dma_desc *)(*pDMA4_NEXT_DESC_PTR))->start_addr;

    if (g_sport0_block_received || g_processing) {
        g_stats.overruns++;
    }

    if (g_stats.blocks > 0) {
        g_stats.period = period;

        if (period < g_stats.period_min) {
            g_stats.period_min = period;
        }
        if (period > g_stats.period_max) {
            g_stats.period_max = period;
        }
    }
    g_stats.blocks++;

    g_sport0_block_received = true;

    // Ensure interrupt is cleared before return.
    ssync();
}

static void _dma_desc_init(void) {

    // Rx Ping.
    g_sport0_rx_dma_a.next_desc = &g_sport0_rx_dma_b;
    g_sport0_rx_dma_a.start_addr = g_codec_rx_buffer_a;
    g_sport0_rx_dma_a.config =
        FLOW_LARGE | DI_EN | WDSIZE_32 | NDSIZE_5 | WNR | DMA2D | DMAEN;

    g_sport0_rx_dma_a.x_count = SPORT_DMA_X_COUNT;
    g_sport0_rx_dma_a.x_mod = SPORT_DMA_X_MOD;
    g_sport0_rx_dma_a.y_count = SPORT_DMA_Y_MOD;
    g_sport0_rx_dma_a.y_mod = SPORT_DMA_Y_COUNT;

    // Rx Pong.
    g_sport0_rx_dma_b.next_desc = &g_sport0_rx_dma_c;
    g_sport0_rx_dma_b.start_addr = g_codec_rx_buffer_b;
    g_sport0_rx_dma_b.config =
        FLOW_LARGE | DI_EN | WDSIZE_32 | NDSIZE_5 | WNR | DMA2D | DMAEN;

    g_sport0_rx_dma_b.x_count = SPORT_DMA_X_COUNT;
    g_sport0_rx_dma_b.x_mod = SPORT_DMA_X_MOD;
    g_sport0_rx_dma_b.y_count = SPORT_DMA_Y_MOD;
    g_sport0_rx_dma_b.y_mod = SPORT_DMA_Y_COUNT;

    // Rx Peng.
    g_sport0_rx_dma_c.next_desc = &g_sport0_rx_dma_a;
    g_sport0_rx_dma_c.start_addr = g_codec_rx_buffer_c;
    g_sport0_rx_dma_c.config =
        FLOW_LARGE | DI_EN | WDSIZE_32 | NDSIZE_5 | WNR | DMA2D | DMAEN;

    g_sport0_rx_dma_c.x_count = SPORT_DMA_X_COUNT;
    g_sport0_rx_dma_c.x_mod = SPORT_DMA_X_MOD;
    g_sport0_rx_dma_c.y_count = SPORT_DMA_Y_MOD;
    g_sport0_rx_dma_c.y_mod = SPORT_DMA_Y_COUNT;

    // Tx Ping.
    g_sport0_tx_dma_a.next_desc = &g_sport0_tx_dma_b;
    g_sport0_tx_dma_a.start_addr = g_codec_tx_buffer_a;
    g_sport0_tx_dma_a.config =
        FLOW_LARGE | WDSIZE_32 | NDSIZE_5 | DMA2D | DMAEN;

    g_sport0_tx_dma_a.x_count = SPORT_DMA_X_COUNT;
    g_sport0_tx_dma_a.x_mod = SPORT_DMA_X_MOD;
    g_sport0_tx_dma_a.y_count = SPORT_DMA_Y_MOD;
    g_sport0_tx_dma_a.y_mod = SPORT_DMA_Y_COUNT;

    // Tx Pong.
    g_sport0_tx_dma_b.next_desc = &g_sport0_tx_dma_c;
    g_sport0_tx_dma_b.start_addr = g_codec_tx_buffer_b;
    g_sport0_tx_dma_b.config =
        FLOW_LARGE | WDSIZE_32 | NDSIZE_5 | DMA2D | DMAEN;

    g_sport0_tx_dma_b.x_count = SPORT_DMA_X_COUNT;
    g_sport0_tx_dma_b.x_mod = SPORT_DMA_X_MOD;
    g_sport0_tx_dma_b.y_count = SPORT_DMA_Y_MOD;
    g_sport0_tx_dma_b.y_mod = SPORT_DMA_Y_COUNT;

    // Tx Peng.
    g_sport0_tx_dma_c.next_desc = &g_sport0_tx_dma_a;
    g_sport0_tx_dma_c.start_addr = g_codec_tx_buffer_c;
    g_sport0_tx_dma_c.config =
        FLOW_LARGE | WDSIZE_32 | NDSIZE_5 | DMA2D | DMAEN;

    g_sport0_tx_dma_c.x_count = SPORT_DMA_X_COUNT;
    g_sport0_tx_dma_c.x_mod = SPORT_DMA_X_MOD;
    g_sport0_tx_dma_c.y_count = SPORT_DMA_Y_MOD;
    g_sport0_tx_dma_c.y_mod = SPORT_DMA_Y_COUNT;
}

/*----- End of file --------------------------------------------------*/
