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
#include "srtc-imx37.h"

/* Sleep with the RAM kept, woken by the power button. See stage_sleep() for
 * the tests. Each level includes the ones before it:
 * DOZE   the core stops, its clock and all else run on
 * WAIT   the core is switched off too
 * STOP   all clocks off, RAM in self-refresh. The supply voltages stay.
 * WAIT and STOP follow the player's Linux, but are not known to have ever run
 * there: its idle loop has a flag set that skips WAIT (kernel 0xc000b914,
 * 0xc0023b68), and nothing is known to suspend it. On the player both came back
 * well in stage 5, but STOP after 0 seconds, so it proves no sleep. */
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
    WAKE_TIME,              /* max_seconds are over. The screen is still off! */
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
    SLEEP_CPU_CLOCK      = -9,  /* WAIT, STOP: the CPU isn't at 532 MHz */
};

/* Coming back proves no sleep, the clocks do */
#define SLEPT_LEAST_MS  5000
enum imx37_slept
{
    SLEPT_TOO_SHORT,        /* less than that: says nothing */
    SLEPT_YES,              /* STOP: the clocks were off. Else: it waited. That
                             * the core was off in WAIT is not shown by this. */
    SLEPT_CLOCKS_RAN,       /* STOP was only a wait */
    SLEPT_CLOCKS_DIFFER,    /* DOZE and WAIT: one of the two is wrong */
    SLEPT_NO_CLOCK,
};

struct imx37_sleep_info
{
    unsigned int seconds;       /* slept, by the SRTC, in all levels together */
    /* The rest is about the last level only */
    int level;
    enum imx37_slept slept;
    unsigned int timer_ms;      /* the same by the GPT, which rests in STOP */
    unsigned int rounds;        /* times asleep: wakes up to feed the watchdog */
    unsigned int clock_alarms;  /* rounds ended by the clock (SRTC) */
    unsigned int timer_alarms;  /* rounds ended by the timer (GPT) */
    unsigned int spurious;      /* rounds ended by neither, nor by a button */
    unsigned int checks;        /* calls of check() */
    unsigned int clock_errors;  /* rounds with an impossible time */
    int late_us;                /* from the GPT's alarm to the core, or -1 */
#ifdef BOOTLOADER
    bool core_was_off;          /* by a register that is only a guess */
#endif
};

/* From the main loop only. Sound and card must be idle: the sound is switched
 * off, and has to be set up again afterwards. Switches the screen off and on
 * again, but not on after WAKE_TIME and WAKE_CHECK. fall_back: if the level is
 * refused or fails, DOZE for what is left of the time. max_seconds 0 = no
 * limit; it can take up to 2 more. check, if not NULL, is called about every 9
 * minutes, with interrupts off and the power chip's lock held; it returns
 * false to end the sleep. info may be NULL. */
enum imx37_wake imx37_sleep(enum imx37_sleep_level level, bool fall_back,
                            unsigned int max_seconds, bool (*check)(void),
                            struct imx37_sleep_info *info);
const char *imx37_wake_name(enum imx37_wake wake);
const char *imx37_slept_name(enum imx37_slept slept);

/* For test/test-sleep.c */
bool level_failed(enum imx37_wake wake);
/* crt0.S */
extern volatile uint32_t abort_wanted, aborts_taken, abort_status;
void take_abort(const char *when);

/* For core_sleep(), only with -DYPR0N_IDLE_WFI_SAFE, or a switch of the debug build */
void imx37_idle(void);
void imx37_idle_log(void);
void imx37_idle_allow(bool on);     /* off until this is called */

#endif /* SLEEP_IMX37_H */
