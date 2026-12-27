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
/* Appends what is new in the RAM log to native-log.txt on the card. In a
 * thread, while the card can be written; otherwise it does nothing. */
void native_log_save(void);

#endif /* CRASH_YPR0N_H */
