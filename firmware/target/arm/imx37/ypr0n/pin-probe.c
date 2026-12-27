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

/* Which CPU voltage does the regulator give when nobody drives its pin? For a
 * test program built with -DYPR0N_CPUFREQ -DYPR0N_PIN_PROBE. No reset is needed
 * for it. See cpufreq_pin_probe(). */

#include "config.h"

#ifdef YPR0N_PIN_PROBE
#include "system.h"
#include "kernel.h"
#include "button.h"
#include "gpio-imx37.h"
#include "console-ypr0n.h"
#include "../../../../../bootloader/ypr0n-stages.h"

int stage_pin(void)
{
    struct pin_probe r;

    con_printf("Middle button: make the pin of the\nCPU voltage free for 25 us, twice,\n"
               "at 200 MHz. Any other: nothing.\n\n");
    if (stage_wait_button(TIMEOUT_BLOCK) != BUTTON_SELECT)
    {
        con_printf("Nothing done\n");
        return -1;
    }
    if (gpio_read(1, 26))
    {
        con_printf("BAD: take the cable out\n");
        return -1;
    }

    con_printf("starting\n");
    sleep(HZ/10);
    const char *why = cpufreq_pin_probe(&r);
    con_printf("mux %lx, pad %lx\n", (unsigned long)r.mux,
               (unsigned long)r.pad);
    con_printf("CPU %ld, then %ld Hz\n", r.hz, r.hz_after);
    if (why)
    {
        con_printf("BAD: %s\n", why);
        return -1;
    }
    con_printf("driven high it reads %d\n", r.driven);
    for (int i = 0; i < 2; i++)
        con_printf("%s: first %d, after %d us %d\n",
                   i ? "after EIM_RW" : "as an input", r.way[i].first,
                   r.way[i].us, r.way[i].last);
    return r.hz_after == CPUFREQ_MAX ? 0 : -1;
}
#endif /* YPR0N_PIN_PROBE */
