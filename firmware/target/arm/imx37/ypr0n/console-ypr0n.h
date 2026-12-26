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
#ifndef CONSOLE_YPR0N_H
#define CONSOLE_YPR0N_H

#include <stdbool.h>
#include <stdint.h>

/* Text straight into a framebuffer, for the test program, crashes, and before
 * the screen driver runs. Everything also goes to the RAM log. Works without
 * MMU, interrupts and heap. */

/* bpp 16, 24 or 32. fb NULL: only the log. */
void con_init(void *fb, int stride, int bpp);
void con_clear(void);
/* Where it writes, NULL = nowhere */
void *con_buffer(void);
/* Text of `scale` times the size, at a pixel position. 24 bits only. */
void con_big(int x, int y, int scale, const char *text);
void con_big_invert(int x, int y, int scale, const char *text, bool invert);
/* Lines wrap, and the screen starts over at the top when it is full */
void con_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* One line at a fixed place, not in the log: counters and button states */
void con_status(int line, const char *fmt, ...)
     __attribute__((format(printf, 2, 3)));
#define CON_LINES   40
#define CON_COLS    40

#endif /* CONSOLE_YPR0N_H */
