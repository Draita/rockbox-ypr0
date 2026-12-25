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
#ifndef GUARDED_WRITES_H
#define GUARDED_WRITES_H

/*
 * HAVE_GUARDED_WRITES: storage which is read only until sdguard_start() has
 * checked the whole file system, and which then takes writes in a few folders
 * only. See sd-guard.c for the sector side and docs/YPR0-NATIVE.md for all of
 * it. HAVE_READONLY_STORAGE stays defined: what needs much writing (the
 * database) stays off.
 */

#include "config.h"

#ifdef HAVE_GUARDED_WRITES

#include <stdbool.h>
#include <stdint.h>
#include "mv.h"

/* The only volume which is ever written */
#define SDGUARD_VOLUME  0

struct sdguard_layout
{
    uint32_t start;         /* boot sector, from the start of the card */
    uint32_t fat;           /* these three from the boot sector */
    uint32_t fsinfo;
    uint32_t data;
    uint32_t fat_sectors;   /* of one copy */
    uint32_t cluster_sectors;
    uint32_t clusters;
    uint32_t root;          /* cluster of the root folder */
};

/** The switch **/

/* Check the card and allow writing. NULL, or why not. Once, at start. */
const char * sdguard_start(void);
bool sdguard_on(void);
/* No more writing until the next start. The first reason is kept. */
void sdguard_stop(const char *reason);
/* As sdguard_stop(), from a panic: no message, no lock */
void sdguard_kill(void);
/* Why writing stopped after sdguard_start() had allowed it, or NULL */
const char * sdguard_stop_reason(void);

/** For the file system **/

/* Is it the first cluster of a folder whose contents may be changed? */
bool sdguard_is_root(long cluster);
const struct sdguard_layout * sdguard_get_layout(void);
uint32_t sdguard_free_clusters(void);

/** For the storage driver **/

/* The only way to a write: 0 when the sectors are on the card */
int sdguard_write(uint32_t start, int count, const void *buf);
/* 0, negative to try again, SDGUARD_GIVE_UP when that has no use. Only
 * sdguard_write() may call it. */
#define SDGUARD_GIVE_UP (-100)
int sd_write_guarded(uint32_t start, int count, const void *buf);
/* A card is in, it has no write protection. Remembers which card it is. */
bool sd_write_possible(void);

/** For the user interface **/

void sdguard_progress(void);    /* called now and then by sdguard_start() */
void sdguard_stopped(void);     /* called once when writing stops */

#endif /* HAVE_GUARDED_WRITES */
#endif /* GUARDED_WRITES_H */
