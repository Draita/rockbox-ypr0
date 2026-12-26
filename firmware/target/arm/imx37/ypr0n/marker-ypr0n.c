/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 by the Rockbox contributors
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
#include "system.h"
#include "marker-ypr0n.h"

#define MARKER  ((volatile struct start_marker *)UNCACHED_ADDR(MARKER_ADDR))

bool marker_get(struct start_marker *marker)
{
    marker->magic = MARKER->magic;
    marker->count = MARKER->count;
    marker->step  = MARKER->step;
    marker->check = MARKER->check;
    if (marker->magic == MARKER_MAGIC &&
        marker->check == ~(marker->magic ^ marker->count ^ marker->step))
        return true;

    marker->count = 0;
    marker->step = STEP_NONE;
    return false;
}

void marker_clear(void)
{
    MARKER->magic = 0;
}

void marker_set_step(unsigned int step)
{
    struct start_marker marker;

    marker_get(&marker);
    /* Not valid while it is half written */
    marker_clear();
    MARKER->count = marker.count;
    MARKER->step  = step;
    MARKER->check = ~(MARKER_MAGIC ^ marker.count ^ step);
    MARKER->magic = MARKER_MAGIC;
    asm volatile ("mcr p15, 0, %0, c7, c10, 4" : : "r"(0));
}
