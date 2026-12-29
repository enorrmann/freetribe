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
 * @file    svc_storage.h
 *
 * @brief   Public API for files in SD card.
 *
 * Functions of FatFs (ff.h) can be used once the card is mounted. Neither
 * these nor FatFs can be called from more than one task at the same time.
 */

#ifndef SVC_STORAGE_H
#define SVC_STORAGE_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

/// Longest file name of a list, with its end.
#define STORAGE_NAME_SIZE 64

/*----- Typedefs -----------------------------------------------------*/

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

/// Start the card and open its file system. Can take up to one second.
t_status svc_storage_mount(void);

/// False if there is no card, or if it stopped answering.
bool svc_storage_ready(void);

/// Size of a file in bytes, or -1 if it can not be opened.
int64_t svc_storage_size(const char *path);

/// Read a whole file. Fails if it does not fit in `size`.
t_status svc_storage_load(const char *path, void *buffer, uint32_t size,
                          uint32_t *length);

/// Names of files that end with `suffix`, in alphabetical order. Returns how
/// many, or -1 if there is no such folder. Hidden files and names that do not
/// fit are not included. If there are more than `max`, the last ones are not.
int32_t svc_storage_list(const char *folder, const char *suffix,
                         char (*names)[STORAGE_NAME_SIZE], uint32_t max);

/// Write a whole file. Old contents are kept until the new ones are complete.
t_status svc_storage_save(const char *path, const void *buffer,
                          uint32_t length);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
