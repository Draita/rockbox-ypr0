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
#include "timer.h"

/* The Rockbox timer for plugins, on top of the GPT alarm */
static uint32_t period, next;

static void timer_isr(void)
{
    /* Follow the plan, not the moment of arrival, or it would run slow. Drop
     * what was missed. */
    next += period;
    if ((int32_t)(next - GPTCNT) <= 0)
        next = GPTCNT + period;
    gpt_set_alarm(next, timer_isr);

    if (pfn_timer != NULL)
        pfn_timer();
}

bool timer_set(long cycles, bool start)
{
    if (cycles < 20) /* more than the CPU could follow */
        return false;

    if (start && pfn_unregister != NULL)
    {
        pfn_unregister();
        pfn_unregister = NULL;
    }

    int oldlevel = disable_irq_save();
    period = cycles;
    restore_irq(oldlevel);
    return true;
}

bool timer_start(void)
{
    next = GPTCNT + period;
    gpt_set_alarm(next, timer_isr);
    return true;
}

void timer_stop(void)
{
    gpt_set_alarm(0, NULL);
}
