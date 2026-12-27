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


#include "config.h"

#ifdef YPR0N_FLASH_READ

#include "system.h"
#include "kernel.h"
#include "ftl-ypr0n.h"
#include "flash-ypr0n.h"
#include "ramlog.h"
#include "storage.h"

/* Internal storage comes first. Behind it are 1 MB of settings of the player
 * (stl1) and 64 MB with NEO-GHOST (stl2), which nothing here gives access to. */
#define OTHER_SECTORS   (2048 + 131072)

static struct mutex lock;
static bool lock_ready;
static uint32_t sectors;

bool flash_ypr0n_open(long ticks)
{
    if (!lock_ready)
    {
        mutex_init(&lock);
        lock_ready = true;
    }

    mutex_lock(&lock);
    const char *why = NULL;
    if (!sectors)
    {
        long start = current_tick;
        why = ftl_open(ticks);
        long ms = (current_tick - start) * (1000 / HZ);
        if (why)
            ramlog_printf("flash: not used, %s, %ld ms, %lu pages", why, ms,
                          (unsigned long)ftl_open_pages());
        else
        {
            sectors = ftl_sectors() - OTHER_SECTORS;
            ramlog_printf("flash: open, read only, %ld ms, %lu pages, %d logs",
                          ms, (unsigned long)ftl_open_pages(), ftl_logs());
        }
    }
    mutex_unlock(&lock);
    return !why;
}

void flash_ypr0n_close(void)
{
    if (!lock_ready)
        return;
    mutex_lock(&lock);
    sectors = 0;
    mutex_unlock(&lock);
}

uint32_t flash_ypr0n_sectors(void)
{
    return sectors;
}

void flash_ypr0n_get_info(struct storage_info *info)
{
    info->sector_size = 512;
    info->num_sectors = sectors;
    info->vendor = "Samsung";
    info->product = "Internal (read)";
    info->revision = "0.00";
}

int flash_ypr0n_read(uint32_t start, int count, void *buf)
{
    int result = -1;

    if (!lock_ready)
        return -1;
    mutex_lock(&lock);
    if (count >= 0 && start <= sectors && (uint32_t)count <= sectors - start)
        result = ftl_read(start, count, buf);
    mutex_unlock(&lock);
    return result;
}

int flash_ypr0n_write(uint32_t start, int count, const void *buf)
{
    (void)start;
    (void)count;
    (void)buf;
    return -1;
}

#endif /* YPR0N_FLASH_READ */
