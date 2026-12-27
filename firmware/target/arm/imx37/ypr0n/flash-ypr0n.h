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

#ifndef FLASH_YPR0N_H
#define FLASH_YPR0N_H

#include <stdbool.h>
#include <stdint.h>

/* Internal storage, what LightROM shows as /dev/stl3, as a drive that can only
 * be read. Only in a build with -DYPR0N_FLASH_READ, see docs/YPR0-FLASH.md. */

/* False if it can't be read safely, or not within `ticks`; the reason is in the
 * RAM log. Each log in use costs 1024 page reads with 8 banks: 0.6 s or more. */
bool flash_ypr0n_open(long ticks);
#define FLASH_OPEN_USB      (5*HZ)      /* a PC is waiting */
#define FLASH_OPEN_LATER    (20*HZ)     /* nobody is */
/* Forgets everything. The chips stay locked. */
void flash_ypr0n_close(void);
/* Sectors of 512 bytes, 0 when it isn't open */
uint32_t flash_ypr0n_sectors(void);
/* 0, or negative. buf is word aligned. */
int flash_ypr0n_read(uint32_t start, int count, void *buf);
struct storage_info;
void flash_ypr0n_get_info(struct storage_info *info);
/* Always fails */
int flash_ypr0n_write(uint32_t start, int count, const void *buf);

#endif /* FLASH_YPR0N_H */
