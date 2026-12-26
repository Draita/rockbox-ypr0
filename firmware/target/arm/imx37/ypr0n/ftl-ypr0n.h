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

#ifndef FTL_YPR0N_H
#define FTL_YPR0N_H

#include <stdint.h>

/* Where each sector of the internal flash is now. Read only, see
 * docs/YPR0-FLASH.md. */

/* Works out the whole state in memory. NULL, or why it can't be trusted. */
const char *ftl_open(void);
/* Sectors of 512 bytes that all partitions have together */
uint32_t ftl_sectors(void);
/* 0, or -1 if any of them can't be read. Wants buf word aligned. */
int ftl_read(uint32_t sector, uint32_t count, void *buf);

#endif /* FTL_YPR0N_H */
