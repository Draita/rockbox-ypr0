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
#ifndef SLEEP_IMX37_H
#define SLEEP_IMX37_H

/* Sleep with the RAM kept, woken by the power button. See stage_sleep() for
 * the tests. Each level includes the ones before it:
 * DOZE   the core stops, its clock and all else run on
 * WAIT   the core is switched off too
 * STOP   all clocks off, RAM in self-refresh. The supply voltages stay.
 * WAIT and STOP follow the player's Linux, but are not known to have ever run
 * on this player: its idle loop has a flag set that skips WAIT (kernel
 * 0xc000b914, 0xc0023b68), and nothing is known to suspend it. */
enum imx37_sleep_level
{
    SLEEP_DOZE = 1,
    SLEEP_WAIT,
    SLEEP_STOP,
};

/* < 0: did not sleep, nothing was changed */
enum imx37_wake
{
    WAKE_BUTTON = 1,        /* Power, already released again */
    WAKE_EXTERNAL_POWER,
    WAKE_TIME,              /* max_seconds are over */
    WAKE_CHECK,             /* check() said no. The screen is still off! */
    WAKE_UNKNOWN,           /* kept waking up without a reason */

    SLEEP_BAD_LEVEL      = -1,
    SLEEP_EXTERNAL_POWER = -2,
    SLEEP_BUTTON_HELD    = -3,
    SLEEP_PMU_ERROR      = -4,  /* can't tell if there is external power */
    SLEEP_WATCHDOG       = -5,  /* off or too short: no way back if it hangs */
    SLEEP_RAM_SETUP      = -6,  /* STOP: not the memory settings of MBoot */
    SLEEP_NO_ALARM       = -7,  /* STOP: the clock's alarm doesn't work */
    SLEEP_NOT_READY      = -8,  /* interrupt controller or L2 refused */
};

struct imx37_sleep_info
{
    unsigned int seconds;       /* slept */
    unsigned int timer_ms;      /* the same by the GPT, which rests in STOP */
    unsigned int rounds;        /* times asleep: wakes up to feed the watchdog */
    unsigned int clock_alarms;  /* rounds ended by the clock (SRTC) */
    unsigned int timer_alarms;  /* rounds ended by the timer (GPT) */
    unsigned int spurious;      /* rounds ended by neither, nor by a button */
    unsigned int checks;        /* calls of check() */
};

/* From the main loop only. Sound and card must be idle: the sound is switched
 * off, and has to be set up again afterwards. Switches the screen off and on
 * again. max_seconds 0 = no limit. check, if not NULL, is called about every 9
 * minutes, with interrupts off and the power chip's lock held; it returns
 * false to end the sleep. info may be NULL. */
enum imx37_wake imx37_sleep(enum imx37_sleep_level level,
                            unsigned int max_seconds, bool (*check)(void),
                            struct imx37_sleep_info *info);
const char *imx37_wake_name(enum imx37_wake wake);

/* The clock in the chip. 0 if it ran already, 1 if it was started, -1 if it
 * doesn't run: then there is no deep sleep. */
int srtc_start(void);
#ifdef YPR0N_MENU
void srtc_stop(void);
#endif

#endif /* SLEEP_IMX37_H */
