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
 * @file    dev_usb.h
 *
 * @brief   What all USB devices have in common: identify and configure.
 */

#ifndef DEV_USB_H
#define DEV_USB_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

#define USB_INTERFACES_MAX 4

// Longest text of a descriptor, in characters.
#define USB_STRING_MAX 31

/*----- Typedefs -----------------------------------------------------*/

/// Functions are called from the interrupt.
typedef struct {

    const uint8_t *device;        ///< Descriptor, aligned to 4.
    const uint8_t *configuration; ///< All its descriptors, aligned to 4.

    const char *const *strings; ///< Number 1 is the first.
    uint8_t string_count;

    uint8_t interfaces;

    void (*configure)(bool on);

    /// False if it does not have that setting. It is always 0 at the start.
    bool (*set_interface)(uint8_t interface, uint8_t setting);

    /// Nothing is received from the host, maybe the cable was removed.
    void (*suspend)(bool suspended);

    void (*frame)(void); ///< See `per_usb_frames`.

} t_usb_device;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

/// Connect to the host. Replaces the previous device.
t_status dev_usb_start(const t_usb_device *device);
void dev_usb_stop(void);

/// True if the host has configured it.
bool dev_usb_configured(void);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
