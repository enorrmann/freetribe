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
 * @file    svc_storage.c
 *
 * @brief   Files in SD card, FatFs over the block driver.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#include "ff.h"

#include "diskio.h"

#include "knl_sched.h"

#include "dev_sd.h"

#include "svc_background.h"
#include "svc_storage.h"

/*----- Macros -------------------------------------------------------*/

#define PATH_LENGTH 128
#define TEMP_SUFFIX ".tmp"

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

static FATFS g_fatfs;

// Large, stack of a task may not have room for it.
static FIL g_file;

static DIR g_dir;
static FILINFO g_info;

static bool g_mounted = false;

// One for this service, others for FatFs.
static t_knl_lock g_lock;
static t_knl_lock g_volume_locks[FF_VOLUMES + 1];

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static t_status _load(const char *path, void *buffer, uint32_t size,
                      uint32_t *length);
static t_status _save(const char *path, const void *buffer, uint32_t length);
static int32_t _list(const char *folder, const char *suffix,
                     char (*names)[STORAGE_NAME_SIZE], uint32_t max);

/*----- Extern function implementations ------------------------------*/

t_status svc_storage_mount(void) {

    if (svc_background_add(dev_sd_task) != SUCCESS) {
        return ERROR;
    }

    knl_lock(&g_lock);

    // Forget the previous card, then read the new one.
    f_mount(NULL, "", 0);

    g_mounted = f_mount(&g_fatfs, "", 1) == FR_OK;

    knl_unlock(&g_lock);

    return g_mounted ? SUCCESS : ERROR;
}

bool svc_storage_ready(void) { return g_mounted && dev_sd_ready(); }

int64_t svc_storage_size(const char *path) {

    FILINFO info;

    if (f_stat(path, &info) != FR_OK || info.fattrib & AM_DIR) {
        return -1;
    }

    return info.fsize;
}

t_status svc_storage_load(const char *path, void *buffer, uint32_t size,
                          uint32_t *length) {

    knl_lock(&g_lock);
    t_status status = _load(path, buffer, size, length);
    knl_unlock(&g_lock);

    return status;
}

int32_t svc_storage_list(const char *folder, const char *suffix,
                         char (*names)[STORAGE_NAME_SIZE], uint32_t max) {

    knl_lock(&g_lock);
    int32_t count = _list(folder, suffix, names, max);
    knl_unlock(&g_lock);

    return count;
}

t_status svc_storage_save(const char *path, const void *buffer,
                          uint32_t length) {

    knl_lock(&g_lock);
    t_status status = _save(path, buffer, length);
    knl_unlock(&g_lock);

    return status;
}

/*----- Functions required by FatFs ----------------------------------*/

int ff_mutex_create(int volume) { return 1; }

void ff_mutex_delete(int volume) {}

int ff_mutex_take(int volume) {

    knl_lock(&g_volume_locks[volume]);
    return 1;
}

void ff_mutex_give(int volume) { knl_unlock(&g_volume_locks[volume]); }

DSTATUS disk_status(BYTE drive) {

    return drive == 0 && dev_sd_ready() ? 0 : STA_NOINIT;
}

DSTATUS disk_initialize(BYTE drive) {

    if (drive != 0 || dev_sd_init() != SUCCESS) {
        return STA_NOINIT;
    }

    return 0;
}

DRESULT disk_read(BYTE drive, BYTE *buffer, LBA_t sector, UINT count) {

    if (drive != 0 || count == 0) {
        return RES_PARERR;
    }

    return dev_sd_read(sector, buffer, count) == SUCCESS ? RES_OK : RES_ERROR;
}

DRESULT disk_write(BYTE drive, const BYTE *buffer, LBA_t sector, UINT count) {

    if (drive != 0 || count == 0) {
        return RES_PARERR;
    }

    return dev_sd_write(sector, buffer, count) == SUCCESS ? RES_OK : RES_ERROR;
}

DRESULT disk_ioctl(BYTE drive, BYTE command, void *buffer) {

    t_sd_info info;

    if (drive != 0) {
        return RES_PARERR;
    }

    switch (command) {

    case CTRL_SYNC:
        return dev_sd_sync() == SUCCESS ? RES_OK : RES_ERROR;

    case GET_SECTOR_COUNT:
        dev_sd_info(&info);
        *(LBA_t *)buffer = info.blocks;
        return RES_OK;

    case GET_SECTOR_SIZE:
        *(WORD *)buffer = SD_BLOCK_SIZE;
        return RES_OK;

    case GET_BLOCK_SIZE:
        // Erase size is not known, only used to format.
        *(DWORD *)buffer = 1;
        return RES_OK;

    default:
        return RES_PARERR;
    }
}

/*----- Static function implementations ------------------------------*/

static t_status _load(const char *path, void *buffer, uint32_t size,
                      uint32_t *length) {

    UINT done = 0;

    if (f_open(&g_file, path, FA_READ) != FR_OK) {
        return ERROR;
    }

    uint32_t file_size = f_size(&g_file);

    bool complete = file_size <= size &&
                    f_read(&g_file, buffer, file_size, &done) == FR_OK &&
                    done == file_size;

    f_close(&g_file);

    if (length != NULL) {
        *length = done;
    }

    return complete ? SUCCESS : ERROR;
}

static int32_t _list(const char *folder, const char *suffix,
                     char (*names)[STORAGE_NAME_SIZE], uint32_t max) {

    uint32_t count = 0;
    uint32_t end = strlen(suffix);
    FRESULT result;

    if (f_opendir(&g_dir, folder) != FR_OK) {
        return -1;
    }

    while ((result = f_readdir(&g_dir, &g_info)) == FR_OK && g_info.fname[0]) {

        const char *name = g_info.fname;
        uint32_t length = strlen(name);

        // Some computers add files that start with a dot.
        if (g_info.fattrib & (AM_DIR | AM_HID | AM_SYS) || name[0] == '.' ||
            length >= STORAGE_NAME_SIZE || length <= end ||
            strcasecmp(&name[length - end], suffix) != 0) {
            continue;
        }

        uint32_t at = count;

        while (at > 0 && strcasecmp(name, names[at - 1]) < 0) {
            at--;
        }

        if (at == max) {
            continue;
        }

        // Last one is lost if there is no more room.
        count += count < max;
        memmove(names[at + 1], names[at],
                (count - at - 1) * STORAGE_NAME_SIZE);
        strcpy(names[at], name);
    }

    f_closedir(&g_dir);

    return result == FR_OK ? (int32_t)count : -1;
}

static t_status _save(const char *path, const void *buffer, uint32_t length) {

    static char temp[PATH_LENGTH + sizeof(TEMP_SUFFIX)];

    UINT done = 0;

    if (strlen(path) > PATH_LENGTH) {
        return ERROR;
    }

    strcpy(temp, path);
    strcat(temp, TEMP_SUFFIX);

    if (f_open(&g_file, temp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
        return ERROR;
    }

    bool complete = f_write(&g_file, buffer, length, &done) == FR_OK &&
                    done == length;

    complete = f_close(&g_file) == FR_OK && complete;

    if (!complete) {
        f_unlink(temp);
        return ERROR;
    }

    // Until here a power failure leaves the old file as it was.
    FRESULT removed = f_unlink(path);

    if ((removed != FR_OK && removed != FR_NO_FILE) ||
        f_rename(temp, path) != FR_OK) {
        return ERROR;
    }

    return SUCCESS;
}

/*----- End of file --------------------------------------------------*/
