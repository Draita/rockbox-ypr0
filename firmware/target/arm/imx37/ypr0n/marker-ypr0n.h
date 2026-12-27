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
#ifndef MARKER_YPR0N_H
#define MARKER_YPR0N_H

/* How far a start came, in RAM that a watchdog reset leaves alone. The guard
 * before Linux looks at it: what is still there at the next start has failed.
 * The same numbers as in utils/ypr0tools/guard/guard.h, which has the rest. */
#define MARKER_ADDR     0x4041f800  /* behind everything the RAM log uses */
/* This while the CPU is stopped in imx37_idle(), otherwise 0. A start that
 * finds it: the player was reset in there. */
#define PAUSE_ADDR      0x4041fc00
#define PAUSE_MAGIC     0x49465730  /* "0WFI" in memory */
/* The same while the internal storage is open, or being opened */
#define INTERNAL_ADDR   0x4041fc10
#define INTERNAL_MAGIC  0x444e414e  /* "NAND" in memory */

#define MARKER_MAGIC    0x4b4d3052  /* "R0MK" in memory */

#define STEP_NONE       0           /* all is well */
#define STEP_LOADING    2           /* reading Rockbox */
#define STEP_ROCKBOX    3           /* started, not yet known to be good */
#define STEP_LINUX      16          /* LightROM at the next start */

struct start_marker { unsigned int magic, count, step, check; };

/* Returns false, and count 0 and STEP_NONE, if there is no valid one */
bool marker_get(struct start_marker *marker);
/* `count` stays what it is */
void marker_set_step(unsigned int step);
/* Rockbox: it runs, or stops because somebody wants it to */
void marker_clear(void);

#endif /* MARKER_YPR0N_H */
