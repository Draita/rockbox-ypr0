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
#include <stdarg.h>
#ifndef CRASH_YPR0N_H
#define CRASH_YPR0N_H

#include <stdbool.h>
#include <stdint.h>

/** For the RAM log, while it happens. From anywhere, interrupts off. **/

void crash_thread(uint32_t psr);
void crash_trace(uint32_t sp);
void crash_hang(unsigned int main_thread);

#ifdef YPR0N_DEBUG
/* What looks like return addresses on a stack. Returns how many. */
int crash_returns(uint32_t sp, uint32_t *to, int max);
#endif

/** At a start **/

/* Before ramlog_init(): how did the last one end? watchdog: that is what
 * restarted the player */
void crash_look(bool watchdog);
/* After it. The line by which the next start finds this one. */
void crash_log_start(void);
/* With the card up: add it to crash.txt if that may be written, or say it. And
 * the whole log to last-log.txt, unless the last one ended as it should. */
void crash_report(void);
#ifdef YPR0N_BACKGROUND_CHECK
/* When the check of the card is over: last-log.txt, only if writing is on */
void crash_log_checked(void);
#endif
/* At a normal end, before writing stops: that file too if the card had errors */
void crash_switch_off(void);
#ifdef YPR0N_IDLE_WFI_SAFE
/* The setting for the CPU's pauses */
enum cpu_pauses
{
    CPU_PAUSES_OFF,
    CPU_PAUSES_ON,
    CPU_PAUSES_NOT_NOW,     /* on from the next start */
};
/* The setting to go on with after how the last start ended. The first time
 * only, after that it returns what it got. */
int cpu_pauses_start(int setting);
void cpu_pauses_set(int setting);
/* The card can be written. Returns once that the setting was changed to off
 * and has to be saved */
bool cpu_pauses_to_save(void);
void cpu_pauses_file(void);
#endif
#ifdef HAVE_NAND_PRESENT
/* On from before the internal storage opens until it is closed, or a normal
 * end: in the RAM, and as a file for if that was without power in between */
void internal_mark(bool on);
/* No file while the battery is nearly empty (at the end it can't be removed any
 * more) or during a sleep (that can end in a switch-off): the next start would
 * take it for a freeze. The mark in the RAM stays, for a real one. */
void internal_low_battery(bool low);
void internal_asleep(bool asleep);
/* A switch-off when nothing can be written: only the mark in the RAM */
void internal_forget(void);
/* The setting to go on with: off if the last start left that mark. The first
 * time only, as cpu_pauses_start(). */
bool internal_start(bool setting);
bool internal_turned_off(void);     /* this start did that */
/* The card can be written. Returns once that the setting has to be saved. */
bool internal_to_save(void);
#endif
/* Appends what is new in the RAM log to native-log.txt on the card. In a
 * thread, while the card can be written; otherwise it does nothing. */
void native_log_save(void);

#endif /* CRASH_YPR0N_H */
