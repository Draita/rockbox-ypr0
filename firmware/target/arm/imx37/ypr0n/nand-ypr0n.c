/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 The Rockbox team
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

/*
 * The internal flash as storage drive 1, for the storage layer. Only in a
 * build with -DYPR0N_FLASH_VOLUME (and YPR0N_FLASH_READ). Every call goes to
 * flash-ypr0n.c, which only reads. Nothing here writes, erases or sleeps.
 */

#include "config.h"

#ifdef YPR0N_FLASH_VOLUME

#include <stdbool.h>
#include <stdint.h>
#include "storage.h"
#include "nand.h"
#include "flash-ypr0n.h"

/* Test build: the flash is opened once, here, at start. Step 4 moves this to
 * the moment that is decided. flash_ypr0n_open() gives up after 5 s. */
static bool tried;

int nand_init(void)
{
    if (!tried)
    {
        tried = true;
        flash_ypr0n_open();     /* failure: drive 1 stays absent, see the RAM log */
    }
    return 0;
}

void nand_close(void)
{
    flash_ypr0n_close();
}

void nand_enable(bool on)
{
    (void)on;
}

void nand_spindown(int seconds)
{
    (void)seconds;
}

void nand_sleepnow(void)
{
}

bool nand_disk_is_active(void)
{
    return false;
}

int nand_soft_reset(void)
{
    return 0;
}

int nand_read_sectors(int drive, sector_t start, int count, void *buf)
{
    (void)drive;
    if (start > UINT32_MAX)
        return -1;
    return flash_ypr0n_read((uint32_t)start, count, buf);
}

int nand_write_sectors(int drive, sector_t start, int count, const void *buf)
{
    (void)drive;
    if (start > UINT32_MAX)
        return -1;
    return flash_ypr0n_write((uint32_t)start, count, buf);  /* always fails */
}

void nand_spin(void)
{
}

int nand_spinup_time(void)
{
    return 0;
}

long nand_last_disk_activity(void)
{
    return 0;
}

void nand_set_led_enabled(bool enabled)
{
    (void)enabled;
}

void nand_get_info(int drive, struct storage_info *info)
{
    (void)drive;
    flash_ypr0n_get_info(info);
}

bool nand_readonly(int drive)
{
    (void)drive;
    return true;
}

bool nand_present(int drive)
{
    (void)drive;
    return flash_ypr0n_sectors() != 0;
}

int nand_num_drives(int first_drive)
{
    (void)first_drive;
    return 1;
}

int nand_event(long id, intptr_t data)
{
    /* Never idle for the storage thread: it would run the "storage is idle"
     * functions while the card is busy. Only the card says when that is. */
    if (id == Q_STORAGE_TICK)
        STG_EVENT_ASSERT_ACTIVE(STORAGE_NAND_BIT);
    return 0;
}

#endif /* YPR0N_FLASH_VOLUME */
