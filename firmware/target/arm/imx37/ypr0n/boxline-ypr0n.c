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
/* The black box: an event as a line of text. Also from the tick. */

#include <stdio.h>
#include <string.h>
#include "config.h"
#include "kernel.h"
#include "blackbox-internal.h"
#include "ccm-imx37.h"

static const char * const irq_names[] =
{
    [INT_SDHC1] = "card", [INT_GPT] = "tick", [INT_SSI2] = "sound",
#ifdef YPR0N_USB_HW
    [INT_USB_OTG] = "USB",
#endif
};

/* How an operation ended, see BOX_RESULT() */
static int ending(char *buf, int size, uint32_t a, const char *going_on)
{
    int time = a >> 16 & 0x7ff;

    if (BOX_RESULT(a) == 0)
        return snprintf(buf, size, "NOT ENDED%s", going_on);
    int len = BOX_RESULT(a) == 1 ? snprintf(buf, size, "good") :
              snprintf(buf, size, "ERROR %d", 1 - (int)BOX_RESULT(a));
    if (a & 1 << 27)
        return len + snprintf(buf + len, size - len, " %d ms", time);
    return len + snprintf(buf + len, size - len, " %d us", time * 16);
}

int box_line(char *buf, int size, const struct box_event *e, int64_t age,
             const struct box_live *live)
{
    static const char * const steps[] =
    {
        ", waits for the bus", ", sets up", ", sends it", ", waits for the answer",
        ", data", ", card busy", ", step not recorded (sd detail is off)"
    };
    static const char * const damage[] = { "code", "copy of code", "gap", "stack" };
    const uint32_t a = e->a, b = e->b;
    const int slot = e->thread & BOX_SLOT;
    char what[110], end[64], name[9] = "";

    if (live && slot < BOX_THREADS)
        for (int i = 0; i < 8; i++)
        {
            char c = live->threads[slot].name[i];
            name[i] = c >= ' ' && c < 127 ? c : 0;
            if (!name[i])
                break;
        }
    if (!name[0])
        snprintf(name, sizeof (name), "t%d", slot);

    switch (e->kind)
    {
    case BOX_TEXT:
        snprintf(what, sizeof (what), "%.8s", (const char *)&e->a);
        break;
    case BOX_I2C:
        ending(end, sizeof (end), a, "");
        if ((a >> 7 & 3) > 1)
            snprintf(what, sizeof (what), "i2c %02lx %02lx=%02lx %s",
                     (unsigned long)a & 0x7f, (unsigned long)b & 0xff,
                     (unsigned long)b >> 8 & 0xff, end);
        else if (b & 1 << 24)
            snprintf(what, sizeof (what), "i2c %02lx %02lx? %02lx %s",
                     (unsigned long)a & 0x7f, (unsigned long)b & 0xff,
                     (unsigned long)b >> 16 & 0xff, end);
        else
            snprintf(what, sizeof (what), "i2c %02lx %02lx? n%d %s",
                     (unsigned long)a & 0x7f, (unsigned long)b & 0xff,
                     (int)(a >> 9 & 0x7f), end);
        break;
    case BOX_SD:
        ending(end, sizeof (end), a,
               (a >> 16 & 0xf) < ARRAYLEN(steps) ? steps[a >> 16 & 0xf] : "");
        snprintf(what, sizeof (what), "sd #%u cmd%d %lx n%d%s%s %s", e->number,
                 (int)(a & 0x3f), (unsigned long)b, (int)(a >> 6 & 0xff),
                 a & 1 << 14 ? " write" : "",
                 a & 1 << 15 ? " (after a stop of the CPU)" : "", end);
        break;
    case BOX_DATA:
    {
        uint32_t irq = (a >> 16 & 0x3f) | (a >> 22 & 0x7f) << 16 |
                       (a >> 29 & 1) << 28;
        snprintf(what, sizeof (what), "sd data %s word %d, PRS %lx IRQ %lx %s",
                 a & 1 << 30 ? "write" : "read", (int)(a & 0xffff),
                 (unsigned long)b, (unsigned long)irq,
                 a & 1u << 31 ? "done" :
                 "NOT DONE (its words, or the look after them)");
        break;
    }
    case BOX_SYSCTL:
        snprintf(what, sizeof (what), "sd SYSCTL %08lx to %08lx",
                 (unsigned long)a, (unsigned long)b);
        break;
    case BOX_PMU:
        snprintf(what, sizeof (what), "power chip %02lx.%lx = %02lx",
                 (unsigned long)a >> 8, (unsigned long)a & 0xff,
                 (unsigned long)b);
        break;
    case BOX_BUTTON:
        snprintf(what, sizeof (what), "buttons %lx", (unsigned long)a);
        break;
    case BOX_CHARGER:
        snprintf(what, sizeof (what), "charger: status %lx, %s, 19.1 %lx",
                 (unsigned long)a, (b >> 8) == 0 ? "no cable" :
                 (b >> 8) == 1 ? "charges" : "stopped", (unsigned long)b & 0xff);
        break;
    case BOX_GATE:
        snprintf(what, sizeof (what), "clock CCGR%d.%d %s from %lx",
                 (int)(a & 0xff) / 16, (int)(a & 0xff) % 16,
                 a & 0x100 ? "on" : "off", (unsigned long)b);
        break;
    case BOX_SWITCH:
        snprintf(what, sizeof (what), "after t%d, goes on at %lx",
                 (int)(a >> 8 & 0xff), (unsigned long)b);
        break;
    case BOX_IRQ:
    {
        unsigned int n = a & 0xff;
        snprintf(what, sizeof (what), "interrupt %d %s at %lx, %d before", n,
                 n < ARRAYLEN(irq_names) && irq_names[n] ? irq_names[n] : "",
                 (unsigned long)b, (int)(a >> 8) - 1);
        break;
    }
    case BOX_MORE:
        snprintf(what, sizeof (what), "%lu more switches, clocks, interrupts",
                 (unsigned long)a);
        break;
    case BOX_MEMORY:
        snprintf(what, sizeof (what), "MEMORY CHANGED at %lx, now %08lx",
                 (unsigned long)a, (unsigned long)b);
        break;
    case BOX_MEMORY_WAS:
        snprintf(what, sizeof (what), "  it was %08lx, %s", (unsigned long)b,
                 a < ARRAYLEN(damage) ? damage[a] : "?");
        break;
    case BOX_STUCK:
        snprintf(what, sizeof (what), a ? "MAIN THREAD STUCK, %lu ms" :
                 "main thread goes on after %lu ms", (unsigned long)b);
        break;
    case BOX_FAULT:
        snprintf(what, sizeof (what), "CRASH at %lx, from %lx", (unsigned long)a,
                 (unsigned long)b);
        break;
    case BOX_TIME:
        snprintf(what, sizeof (what), "(time mark, %lu min after the start)",
                 (unsigned long)a / (HZ * 60));
        break;
    case BOX_SLEPT:
        snprintf(what, sizeof (what), "(was asleep for %lu s)", (unsigned long)(a & ~BOX_ROUNDS) / 1000);
        break;
    default:
        snprintf(what, sizeof (what), "? %d %lx %lx", e->kind,
                 (unsigned long)a, (unsigned long)b);
    }

    uint64_t us = age < 0 ? -age : age;
    int len = snprintf(buf, size, "%c%lu.%06lu %s%s%s %s", age < 0 ? '+' : '-',
                       (unsigned long)(us / 1000000), (unsigned long)(us % 1000000),
                       name, e->thread & BOX_IN_IRQ ? "/irq" : "",
                       e->thread & BOX_NO_IRQ ? "/off" : "", what);
    return MIN(len, size - 1);
}
