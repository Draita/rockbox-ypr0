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
#ifndef SD_TARGET_H
#define SD_TARGET_H

#include <stdbool.h>
#include <stdint.h>

/* The card detect switch: true while a card is in the slot */
bool sd_ypr0n_inserted(void);

/* Bus clock in Hz as programmed now; 0 if the controller could not start */
uint32_t sd_ypr0n_bus_clock(void);

/*
 * Allow (or stop allowing) SD high speed, for cards which report it. Off by
 * default, see sd-ypr0n.c. The card is started over on the next access.
 */
void sd_ypr0n_allow_high_speed(bool allow);

/* Commands which failed since the start. sdmmc_host tries again by itself. */
unsigned int sd_ypr0n_errors(void);

/* Debug screen: speed and CPU load, sd-speed-ypr0n.c */
bool dbg_sd_speed(void);

/* For sdguard_start(): with which of the ways in sd-ypr0n.c to write */
#define SD_WRITE_WAYS   5
void sd_ypr0n_set_write_way(int way);
/* What went wrong first in a way: command, error, block, IRQSTAT, PRSSTAT and
 * the last card status. False if nothing did. */
bool sd_ypr0n_write_trouble(int way, char *buf, size_t len);

#ifdef HAVE_SUSPEND
/* Around a sleep, from the main thread. In between nobody gets to the card. */
void sd_ypr0n_suspend(void);
/* A card that stayed in the slot is still initialised and goes on as before.
 * Any other is announced as removed, and inserted if there is one now. */
void sd_ypr0n_resume(void);
/* There is a card, but it isn't mounted yet */
bool sd_ypr0n_resume_busy(void);
#endif

#endif /* SD_TARGET_H */
