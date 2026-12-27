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
#ifndef START_YPR0N_H
#define START_YPR0N_H

#include <stdbool.h>

/* The start of Rockbox, up to the main menu. After 8 s without it the timer's
 * interrupt shows on the screen where it is, for a photo. After 90 s it
 * restarts; the second time in a row the guard starts LightROM. Until the menu
 * is there wdt_feed() does nothing, so nothing can keep a hang going. */

/* Where it is, for the screen. The text must stay (a string constant). From
 * the CHART() marks in apps. */
void start_step(const char *text);
/* From system_init() */
void start_begin(void);
/* What comes now ends the start the first time it waits for a button */
void start_menu_next(void);
/* The main thread waits for a button */
void start_button_wait(void);
/* The menu is there, or a screen that waits for somebody */
void start_end(void);
/* The music database is being built and gets further: the time starts again,
 * up to 15 minutes in all */
void start_gets_on(void);
bool start_running(void);
#ifdef YPR0N_DEBUG
/* The same picture later, from the tick, `ticks` since it began. And when it is
 * over: the next time the main thread waits for a button it draws again. */
void start_show_hang(long ticks);
void start_hang_over(void);
#endif
/* Every tick, in the interrupt */
void start_tick(void);

#endif /* START_YPR0N_H */
