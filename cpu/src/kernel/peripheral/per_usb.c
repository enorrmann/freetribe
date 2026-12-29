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
 * @file    per_usb.c
 *
 * @brief   Driver for USB0 as a device, at 12 Mbit/s.
 *
 * See chapter 25 of the reference manual (spruh84c). The core has its own
 * interrupt registers, but in this mode only those of the wrapper of TI can be
 * read. Reading the others clears events.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "csl_interrupt.h"
#include "csl_psc.h"
#include "hw_psc_AM1808.h"
#include "hw_types.h"
#include "hw_usbphyGS60.h"
#include "soc_AM1808.h"

#include "per_usb.h"

#include "svc_delay.h"

/*----- Macros -------------------------------------------------------*/

// Wrapper.
#define WRAPPER_REG(offset) HWREG(SOC_USB_0_OTG_BASE + (offset))

#define CTRLR 0x04
#define INTCLRR 0x28
#define INTMSKSETR 0x30
#define INTMSKCLRR 0x34
#define INTMASKEDR 0x38
#define EOIR 0x3c

#define CTRLR_RESET (1 << 0)

#define EVENT_CONTROL (1 << 0)
#define EVENT_BUS_SHIFT 16
#define EVENT_ALL 0x01ff1e1f

// Core.
#define CORE_REG8(offset) HWREGB(SOC_USB_0_BASE + (offset))
#define CORE_REG16(offset) HWREGH(SOC_USB_0_BASE + (offset))
#define CORE_REG32(offset) HWREG(SOC_USB_0_BASE + (offset))

#define FADDR 0x00
#define POWER 0x01
#define INTRTXE 0x06
#define INTRRXE 0x08
#define INTRUSBE 0x0b
#define INDEX 0x0e
#define FIFO(endpoint) (0x20 + 4 * (endpoint))
#define TXFIFOSZ 0x62
#define RXFIFOSZ 0x63
#define TXFIFOADDR 0x64
#define RXFIFOADDR 0x66

// Not indexed, one group for each endpoint.
#define ENDPOINT(endpoint, offset) (0x100 + 16 * (endpoint) + (offset))
#define TXMAXP 0x00
#define TXCSR 0x02
#define RXMAXP 0x04
#define RXCSR 0x06
#define RXCOUNT 0x08

#define POWER_ISOUPDATE (1 << 7)
#define POWER_SOFTCONN (1 << 6)
#define POWER_HSEN (1 << 5)

#define BUS_SUSPEND (1 << 0)
#define BUS_RESUME (1 << 1)
#define BUS_RESET (1 << 2)
#define BUS_FRAME (1 << 3)

#define FIFOSZ_DOUBLE (1 << 4)

#define TXCSR_READY (1 << 0)
#define TXCSR_NOT_EMPTY (1 << 1)
#define TXCSR_FLUSH (1 << 3)
#define TXCSR_MODE (1 << 13)
#define TXCSR_ISO (1 << 14)
#define TXCSR_IDLE (TXCSR_ISO | TXCSR_MODE)

#define RXCSR_READY (1 << 0)
#define RXCSR_OVERRUN (1 << 2)
#define RXCSR_DATAERROR (1 << 3)
#define RXCSR_FLUSH (1 << 4)
#define RXCSR_PID_ERROR (1 << 12)
#define RXCSR_ISO (1 << 14)

// Memory for packets. Control endpoint has a fixed place at the start.
#define FIFO_MEMORY 4096

#define ENDPOINTS 4

// Same as factory firmware: device, reference of 24 MHz from the oscillator,
// comparators on, and PLL always on.
#define PHY_CONFIG                                                             \
    (CFGCHIP2_FORCE_DEVICE | CFGCHIP2_USB2PHYCLKMUX | CFGCHIP2_DATPOL |        \
     CFGCHIP2_PHY_PLLON | CFGCHIP2_SESENDEN | CFGCHIP2_VBDTCTEN |              \
     CFGCHIP2_REFFREQ_24MHZ)

#define PHY_FIELDS                                                             \
    (CFGCHIP2_OTGMODE | CFGCHIP2_PHYPWRDN | CFGCHIP2_OTGPWRDN |                \
     CFGCHIP2_REFFREQ | PHY_CONFIG)

#define RESET_US 20
#define TIMEOUT_US 20000

// Has a whole ms to answer, so others go first.
/// TODO: Centralised header for interrupt priorities.
#define USB_INT_CHANNEL 8

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

static const t_usb_events *g_events;

static uint32_t g_fifo_used;
static uint32_t g_errors;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static void _isr(void);
static void _interrupts(void);
static bool _wait(volatile uint32_t *address, uint32_t mask, uint32_t value);

/*----- Extern function implementations ------------------------------*/

t_status per_usb_init(const t_usb_events *events) {

    volatile uint32_t *phy = (volatile uint32_t *)CFGCHIP2_USBPHYCTRL;
    volatile uint32_t *control =
        (volatile uint32_t *)(SOC_USB_0_OTG_BASE + CTRLR);

    g_events = events;

    PSCModuleControl(SOC_PSC_1_REGS, HW_PSC_USB0, 0, PSC_MDCTL_NEXT_ENABLE);
    IntSystemDisable(SYS_INT_USB0);

    *control = CTRLR_RESET;

    if (!_wait(control, CTRLR_RESET, 0)) {
        return ERROR;
    }

    *phy |= CFGCHIP2_RESET;
    delay_block_us(RESET_US);
    *phy = (*phy & ~(CFGCHIP2_RESET | PHY_FIELDS)) | PHY_CONFIG;

    if (!_wait(phy, CFGCHIP2_PHYCLKGD, CFGCHIP2_PHYCLKGD)) {
        return ERROR;
    }

    // Not at 480 Mbit/s, where frames would interrupt 8 times each ms. Packets
    // wait for the next frame, so they are never sent earlier than expected.
    CORE_REG8(POWER) = POWER_ISOUPDATE;

    per_usb_close_all();
    _interrupts();
    CORE_REG8(INTRUSBE) = BUS_RESET | BUS_SUSPEND | BUS_RESUME;

    IntRegister(SYS_INT_USB0, _isr);
    IntChannelSet(SYS_INT_USB0, USB_INT_CHANNEL);
    IntSystemStatusClear(SYS_INT_USB0);
    IntSystemEnable(SYS_INT_USB0);

    WRAPPER_REG(INTCLRR) = EVENT_ALL;
    WRAPPER_REG(INTMSKSETR) = EVENT_ALL;
    WRAPPER_REG(EOIR) = 0;

    return SUCCESS;
}

void per_usb_connect(bool connect) {

    CORE_REG8(POWER) = POWER_ISOUPDATE | (connect ? POWER_SOFTCONN : 0);
}

void per_usb_address(uint8_t address) { CORE_REG8(FADDR) = address; }

void per_usb_frames(bool enable) {

    CORE_REG8(INTRUSBE) =
        BUS_RESET | BUS_SUSPEND | BUS_RESUME | (enable ? BUS_FRAME : 0);
}

uint16_t per_usb_control_status(void) {

    return CORE_REG16(ENDPOINT(0, TXCSR));
}

void per_usb_control_set(uint16_t bits) {

    CORE_REG16(ENDPOINT(0, TXCSR)) = bits;
}

uint32_t per_usb_control_count(void) {

    return CORE_REG16(ENDPOINT(0, RXCOUNT)) & 0x7f;
}

void per_usb_fifo_read(uint8_t endpoint, void *data, uint32_t length) {

    uint32_t *word = data;

    for (; length >= 4; length -= 4) {
        *word++ = CORE_REG32(FIFO(endpoint));
    }

    uint8_t *byte = (uint8_t *)word;

    if (length & 2) {
        *(uint16_t *)byte = CORE_REG16(FIFO(endpoint));
        byte += 2;
    }
    if (length & 1) {
        *byte = CORE_REG8(FIFO(endpoint));
    }
}

void per_usb_fifo_write(uint8_t endpoint, const void *data, uint32_t length) {

    const uint32_t *word = data;

    for (; length >= 4; length -= 4) {
        CORE_REG32(FIFO(endpoint)) = *word++;
    }

    const uint8_t *byte = (const uint8_t *)word;

    if (length & 2) {
        CORE_REG16(FIFO(endpoint)) = *(const uint16_t *)byte;
        byte += 2;
    }
    if (length & 1) {
        CORE_REG8(FIFO(endpoint)) = *byte;
    }
}

void per_usb_close_all(void) {

    for (uint32_t i = 1; i <= ENDPOINTS; i++) {
        per_usb_flush(i);
        per_usb_flush(i | USB_IN);
    }

    g_fifo_used = USB_CONTROL_SIZE;
}

t_status per_usb_open(uint8_t address, uint32_t size, uint32_t packets) {

    uint32_t endpoint = USB_NUMBER(address);
    uint32_t code = 0;

    while ((8u << code) < size) {
        code++;
    }

    uint32_t length = (8u << code) * packets;

    if (endpoint < 1 || endpoint > ENDPOINTS ||
        g_fifo_used + length > FIFO_MEMORY) {
        return ERROR;
    }

    if (packets == 2) {
        code |= FIFOSZ_DOUBLE;
    }

    CORE_REG8(INDEX) = endpoint;

    if (address & USB_IN) {
        CORE_REG8(TXFIFOSZ) = code;
        CORE_REG16(TXFIFOADDR) = g_fifo_used / 8;
        CORE_REG16(ENDPOINT(endpoint, TXMAXP)) = size;
    } else {
        CORE_REG8(RXFIFOSZ) = code;
        CORE_REG16(RXFIFOADDR) = g_fifo_used / 8;
        CORE_REG16(ENDPOINT(endpoint, RXMAXP)) = size;
    }

    g_fifo_used += length;

    per_usb_flush(address);

    return SUCCESS;
}

void per_usb_flush(uint8_t address) {

    uint32_t endpoint = USB_NUMBER(address);

    if (address & USB_IN) {

        CORE_REG16(ENDPOINT(endpoint, TXCSR)) = TXCSR_IDLE;

        // Once for each packet that can be waiting. Has no effect without
        // READY, which is 0 if only one of two is waiting.
        for (uint32_t i = 0; i < 2 && CORE_REG16(ENDPOINT(endpoint, TXCSR)) &
                                          TXCSR_NOT_EMPTY;
             i++) {
            CORE_REG16(ENDPOINT(endpoint, TXCSR)) =
                TXCSR_IDLE | TXCSR_FLUSH | TXCSR_READY;
        }

    } else {
        for (uint32_t i = 0; i < 2; i++) {
            CORE_REG16(ENDPOINT(endpoint, RXCSR)) =
                RXCSR_ISO | RXCSR_FLUSH | RXCSR_READY;
        }
        CORE_REG16(ENDPOINT(endpoint, RXCSR)) = RXCSR_ISO | RXCSR_READY;
    }
}

bool per_usb_ready(uint8_t address) {

    uint32_t endpoint = USB_NUMBER(address);

    return !(CORE_REG16(ENDPOINT(endpoint, TXCSR)) & TXCSR_READY);
}

void per_usb_send(uint8_t address, const void *data, uint32_t length) {

    uint32_t endpoint = USB_NUMBER(address);

    per_usb_fifo_write(endpoint, data, length);

    CORE_REG16(ENDPOINT(endpoint, TXCSR)) = TXCSR_IDLE | TXCSR_READY;
}

bool per_usb_receive(uint8_t address, void *data, uint32_t *length) {

    uint32_t endpoint = USB_NUMBER(address);
    uint16_t status = CORE_REG16(ENDPOINT(endpoint, RXCSR));

    if (!(status & RXCSR_READY)) {
        return false;
    }

    *length = CORE_REG16(ENDPOINT(endpoint, RXCOUNT));

    if (*length > CORE_REG16(ENDPOINT(endpoint, RXMAXP))) {
        // Host does not respect the descriptor, and `data` is not that long.
        per_usb_flush(address);
        g_errors++;
        *length = 0;
        return true;
    }

    per_usb_fifo_read(endpoint, data, *length);

    // Free its place, and forget errors.
    CORE_REG16(ENDPOINT(endpoint, RXCSR)) = RXCSR_ISO;

    if (status & (RXCSR_OVERRUN | RXCSR_DATAERROR | RXCSR_PID_ERROR)) {
        g_errors++;
    }

    return true;
}

uint32_t per_usb_errors(void) { return g_errors; }

/*----- Static function implementations ------------------------------*/

static void _isr(void) {

    IntSystemStatusClear(SYS_INT_USB0);

    // Clear only what we have seen, and before doing it. Something that comes
    // later interrupts again.
    uint32_t events = WRAPPER_REG(INTMASKEDR);
    WRAPPER_REG(INTCLRR) = events;

    uint32_t bus = events >> EVENT_BUS_SHIFT;

    if (bus & BUS_SUSPEND) {
        g_events->suspend(true);
    }

    if (bus & BUS_RESUME) {
        g_events->suspend(false);
    }

    if (bus & BUS_RESET) {
        // The core has cleared its registers.
        per_usb_close_all();
        _interrupts();
        g_events->reset();
    }

    if (events & EVENT_CONTROL) {
        g_events->control();
    }

    if (bus & BUS_FRAME) {
        g_events->frame();
    }

    // Without this there are no more interrupts.
    WRAPPER_REG(EOIR) = 0;
}

/// Only control endpoint. Others are looked at once each frame.
static void _interrupts(void) {

    CORE_REG16(INTRTXE) = 1;
    CORE_REG16(INTRRXE) = 0;
}

static bool _wait(volatile uint32_t *address, uint32_t mask, uint32_t value) {

    t_delay_state timeout;
    bool expired;

    delay_start(&timeout, TIMEOUT_US);

    do {
        expired = delay_us(&timeout);

        if ((*address & mask) == value) {
            return true;
        }
    } while (!expired);

    return false;
}

/*----- End of file --------------------------------------------------*/
