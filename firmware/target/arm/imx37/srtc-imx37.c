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
#include "kernel.h"
#include "imx37.h"
#include "ccm-imx37.h"
#include "ramlog.h"
#include "srtc-imx37.h"
#include "srtc-imx37-internal.h"

#define SRTC_LPSCMR         REG32(SRTC_BASE_ADDR + 0x00)    /* seconds */
#define SRTC_LPSCLR         REG32(SRTC_BASE_ADDR + 0x04)    /* bits 31-17 */
#define LPCR_ALARM          (1 << 4 | 1 << 7)   /* WAE and ALP */
#define SRTC_LPPDR          REG32(SRTC_BASE_ADDR + 0x18)
#define LPPDR_INIT          0x41736166  /* for the detection of power glitches */
#define SRTC_HPISR          REG32(SRTC_BASE_ADDR + 0x34)
#define HPISR_WPLP          (1 << 21)           /* write still on its way */

/** The clock in the chip (SRTC): 32 kHz, runs always once it was started **/

void srtc_sync(void)
{
    /* Registers are taken over at 32 kHz */
    for (int i = 0; i < 100 && (SRTC_HPISR & HPISR_WPLP); i++)
        udelay(50);
    udelay(100);
}

uint32_t srtc_seconds(void)
{
    uint32_t now = SRTC_LPSCMR, again;

    for (int i = 0; i < 10 && (again = SRTC_LPSCMR) != now; i++)
        now = again;
    return now;
}

/* The same with the part below the seconds: 32768 per second */
uint64_t srtc_ticks(void)
{
    uint32_t high = SRTC_LPSCMR, low = SRTC_LPSCLR;

    for (int i = 0; i < 10; i++)
    {
        uint32_t high2 = SRTC_LPSCMR, low2 = SRTC_LPSCLR;
        if (high2 == high && low2 == low)
            break;
        high = high2;
        low = low2;
    }
    return (uint64_t)high << 15 | low >> 17;
}

/* Comes after more than seconds - 1. At least 2: with 1 the second could be
 * over before the alarm is set, and nothing would wake STOP any more. */
void srtc_alarm(unsigned int seconds)
{
    seconds = MAX(seconds, 2);
    SRTC_LPSAR = srtc_seconds() + seconds;
    srtc_sync();
    SRTC_LPSR = LPSR_ALP;
    srtc_sync();
    SRTC_LPCR |= LPCR_ALARM;
    srtc_sync();
}

bool srtc_alarm_came(void)
{
    return (SRTC_LPSR & LPSR_ALP) &&
           (TZIC_PND(INT_SRTC_NTZ / 32) & 1u << (INT_SRTC_NTZ % 32));
}

/* As the kernel's mxc_rtc_probe (0xc013d324 to 0xc013d3f4), the way it takes
 * where the chip's fuses don't ask for more: only then is 8 enough. */
int srtc_start(void)
{
    int result = 0;

    ccm_gate(CG_RTC, true);
    if (!(SRTC_LPCR & LPCR_EN_LP))
    {
        SRTC_LPPDR = LPPDR_INIT;
        srtc_sync();
        SRTC_LPSR = ~0u;
        srtc_sync();
        SRTC_LPCR = LPCR_EN_LP;
        srtc_sync();

        /* The part below the seconds changes every 31 us */
        uint32_t was = SRTC_LPSCLR;
        result = -1;
        for (int i = 0; i < 20 && result < 0; i++)
        {
            udelay(100);
            if (SRTC_LPSCLR != was)
                result = 1;
        }
    }
    ccm_gate(CG_RTC, false);
    return result;
}

#ifdef YPR0N_MENU
void srtc_stop(void)
{
    ccm_gate(CG_RTC, true);
    SRTC_LPCR &= ~LPCR_EN_LP;
    srtc_sync();
    ccm_gate(CG_RTC, false);
}
#endif

/* Awake: does the alarm come, and in time? */
bool srtc_alarm_works(void)
{
    uint32_t start = GPTCNT;

    srtc_alarm(2);
    for (int i = 0; i < 400 && !srtc_alarm_came(); i++)
        udelay(10000);

    uint32_t us = GPTCNT - start;
    bool good = srtc_alarm_came() && us > 900000 && us < 2300000;
    ramlog_printf("sleep: test alarm %s after %lu us", good ? "good" : "BAD",
                  (unsigned long)us);
    return good;
}
