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
 * @file    per_usb.h
 *
 * @brief   Driver for USB0 as a device, at 12 Mbit/s.
 */

#ifndef PER_USB_H
#define PER_USB_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

// Endpoint addresses, as in descriptors.
#define USB_IN 0x80
#define USB_NUMBER(address) ((address) & 0x0f)

#define USB_CONTROL_SIZE 64

// Bits of the control endpoint (PERI_CSR0).
#define USB_CONTROL_RECEIVED (1 << 0)
#define USB_CONTROL_SEND (1 << 1)
#define USB_CONTROL_STALLED (1 << 2)
#define USB_CONTROL_END (1 << 3)
#define USB_CONTROL_ABORTED (1 << 4)
#define USB_CONTROL_STALL (1 << 5)
#define USB_CONTROL_TAKEN (1 << 6)
#define USB_CONTROL_ABORT_SEEN (1 << 7)

/*----- Typedefs -----------------------------------------------------*/

/// All are called from the interrupt.
typedef struct {
    void (*reset)(void);
    void (*suspend)(bool suspended);
    void (*control)(void); ///< Something happened in the control endpoint.
    void (*frame)(void);   ///< Each ms, if enabled with `per_usb_frames`.
} t_usb_events;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

/// Start disconnected.
t_status per_usb_init(const t_usb_events *events);

// The rest are for the interrupt, or with interrupts disabled.

void per_usb_connect(bool connect);
void per_usb_address(uint8_t address);
void per_usb_frames(bool enable);

uint16_t per_usb_control_status(void);
void per_usb_control_set(uint16_t bits);
uint32_t per_usb_control_count(void);

/// `data` is aligned to 4.
void per_usb_fifo_read(uint8_t endpoint, void *data, uint32_t length);
void per_usb_fifo_write(uint8_t endpoint, const void *data, uint32_t length);

/// Forget endpoints and free their memory. Control endpoint is not affected.
void per_usb_close_all(void);

/// Isochronous. `packets` is 1, or 2 to have one in use while other is moved.
t_status per_usb_open(uint8_t address, uint32_t size, uint32_t packets);

void per_usb_flush(uint8_t address);

/// True if `per_usb_send` has where to put a packet.
bool per_usb_ready(uint8_t address);
void per_usb_send(uint8_t address, const void *data, uint32_t length);

/// Take a packet, if there is one. `data` has the size of the endpoint.
bool per_usb_receive(uint8_t address, void *data, uint32_t *length);

/// Packets damaged, or lost because nobody took the previous ones.
uint32_t per_usb_errors(void);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
