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
#ifndef COLD_YPR0N_H
#define COLD_YPR0N_H

/* What Linux sets up once and the drivers do not: for a start right after
 * MBoot. After Linux there is nothing left to do, then nothing is written. */

/* First of all, while neither the timer nor I2C runs */
void cold_clocks(void);
/* Pads and the clock in the chip. Needs the timer and the log. */
void cold_board(void);

/* For native_start(), just before the jump and only after a start from Linux:
 * logs where Linux's hardware is not as after MBoot and nobody sets it, and
 * puts back what can be put back without harm. So a start from Linux tests the
 * functions above too. */
void cold_log(void);
void cold_put_back(void);

#endif /* COLD_YPR0N_H */
