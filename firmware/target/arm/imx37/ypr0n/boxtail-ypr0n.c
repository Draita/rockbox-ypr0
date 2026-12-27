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
/* The black box: a summary for the RAM log, which LightROM's side and a normal
 * Rockbox save. At 200 MHz one line of it takes as long as the sound's FIFO lasts,
 * so a thread makes it, with interrupts on. When that thread stands still the tick
 * goes on with it, one line or one thread at a time. */

#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "thread.h"
#ifndef PCM_YPR0N_SDMA
#include "pcm-ypr0n.h"
#endif
#include "blackbox-internal.h"
#include "ramlog.h"

#define MOST        14                  /* of one list */
static const struct { uint8_t list, want; } parts[] =
    { { LIST_RARE, MOST }, { LIST_SD, 10 }, { LIST_DATA, 3 }, { LIST_FAST, 6 } };

static char text[RAMLOG_TAIL_SIZE];
static int len;
static uint32_t sum, power;             /* see ramlog_tail() */

static void add(int n)
{
    for (; n > 0; n--)
    {
        sum = sum * 33 + (unsigned char)text[len++];
        power *= 33;
    }
}

/* True: that was the last step of a whole one */
static bool step(void)
{
    static struct box_event e[MOST];
    static int64_t age[MOST];
    static unsigned int part;
    static int item, count, thread;
    static uint32_t begun;              /* all lines count from here */

    if (part == 0 && item == 0)
    {
        begun = GPTCNT;
        len = sum = 0;
        power = 1;
        add(snprintf(text, 100, "box: %lu s, tick at %lx, irq off at %lx, irq "
                     "%lx, thread %lx\n", (unsigned long)(current_tick / HZ),
                     (unsigned long)LIVE->tick_pc,
                     (unsigned long)LIVE->irqs_off - 8,
                     (unsigned long)LIVE->irq, (unsigned long)LIVE->thread));
    }
    if (part < ARRAYLEN(parts))
    {
        if (item == 0)
        {
            count = box_recent(parts[part].list, parts[part].want, e, age);
            for (int i = 0; i < count; i++)
                age[i] -= (uint32_t)(GPTCNT - begun);
        }
        if (item < count && len < (int)sizeof (text) - 80)
        {
            int n = box_line(text + len, 78, &e[item], age[item],
                             (const struct box_live *)LIVE);
            text[len + n] = '\n';
            add(n + 1);
        }
        if (++item >= count)
        {
            item = 0;
            part++;
        }
        return false;
    }
    if (item == 0)
    {
        ramlog_tail(text, len, sum, power);
        LIVE->threads_time = GPTCNT;
        thread = 0;
        item = 1;
        return false;
    }
    while (thread < BOX_THREADS && !box_thread(thread++));
    if (thread < BOX_THREADS)
        return false;
    part = 0;
    item = 0;
    return true;
}

static volatile long made;              /* tick of the last whole one */
static bool has_thread;
static volatile bool busy;              /* the thread is in a step */

static bool thread_step(void)
{
    busy = true;
    asm volatile ("" : : : "memory");
    const bool whole = step();
    asm volatile ("" : : : "memory");
    busy = false;
    return whole;
}

static void tail_thread(void)
{
    while (1)
    {
        while (!thread_step())
            yield();
        made = current_tick;
        /* often at the start, when much happens */
        sleep(current_tick < HZ*10 ? HZ/5 : HZ);
    }
}

/* From the tick */
void box_tail_tick(void)
{
    /* Not in the middle of its step: that has no wait, so it can only hang
     * there in an interrupt, and then there is no tick either */
    if (busy || (has_thread && TIME_BEFORE(current_tick, made + HZ*3/2)))
        return;
#if defined(HAVE_ADJUSTABLE_CPU_FREQ) && !defined(PCM_YPR0N_SDMA)
    /* Fill the sound's FIFO first, as cpufreq-imx37.c does */
    if (!pcm_ypr0n_can_wait())
        return;
    pcm_ypr0n_feed();
#endif
    step();
}

void box_tail_start(void)
{
    static long stack[0x1000 / sizeof (long)];

    made = current_tick;
    has_thread = true;
    create_thread(tail_thread, stack, sizeof (stack), 0, "box"
                  IF_PRIO(, PRIORITY_SYSTEM) IF_COP(, CPU));
}

/* To the RAM log, and from there to the screen */
void box_tell_stuck(const char *why, long ms)
{
    struct box_event e[5];
    int64_t age[5];
    char line[80];

    box_event(BOX_STUCK, 1, ms);
    ramlog_printf("box: %s, main thread last seen %ld ms ago", why, ms);
    wdt_log_hang();
    for (int l = LISTS - 1; l >= 0; l--)
    {
        int n = box_recent(l, l == LIST_DATA ? 1 : 5, e, age);
        for (int i = 0; i < n; i++)
        {
            box_line(line, sizeof (line), &e[i], age[i],
                     (const struct box_live *)LIVE);
            ramlog_puts(line);
        }
    }
    ramlog_puts("If it goes off: press Power shortly, soon");
}
