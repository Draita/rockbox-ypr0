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
/* Keeps the clock of the power controller (gpc_dvfs_clk) on while loaded.
 *
 * The kernel's idle routine switches it on before it lets the hardware power
 * the CPU down (arch_idle c0023b50). The suspend routine
 * (mx37_suspend_enter c0028898) starts the same power-down without it, and
 * the other users give the clock back earlier in the suspend
 * (c00355a0, c0035a98). Load this before writing to /sys/power/state. */

#include "kmod.h"

struct clk;
struct clk *clk_get(void *dev, const char *id);
void clk_put(struct clk *clk);
int clk_enable(struct clk *clk);
void clk_disable(struct clk *clk);
int clk_get_usecount(struct clk *clk);

#define CCM_CCGR5   (*(volatile u32 *)0xfc28c09c)   /* 0xe3f8c09c */

static const struct kernel_word words[] =
{
    { 0xc0023ba4, 0xe89da830 }, /* arch_idle */
    { 0xc0023bb0, 0xc01f8705 }, /* its "gpc_dvfs_clk" */
    { 0xc00288dc, 0xebffec54 }, /* mx37_suspend_enter: bl mxc_cpu_lp_set */
    { 0xc0023b40, 0xfc28c000 }, /* CCM is mapped here */
};

static struct clk *clk;

static int sleepfix_init(void)
{
    int before, ret;

    if (!kernel_ok(words, sizeof words / sizeof *words))
        return -ENODEV;
    clk = clk_get(0, "gpc_dvfs_clk");
    if (!clk || (u32)clk > (u32)-4096)
        return -ENODEV;
    before = clk_get_usecount(clk);
    ret = clk_enable(clk);
    if (!ret && CCM_CCGR5 >> 30 != 3)
    {
        clk_disable(clk);
        ret = -EIO;
    }
    if (ret)
    {
        clk_put(clk);
        printk("<3>sleepfix: the clock doesn't start: %d\n", ret);
        return ret;
    }
    printk("<6>sleepfix: gpc_dvfs_clk stays on, had %d users\n", before);
    return 0;
}

static void sleepfix_exit(void)
{
    clk_disable(clk);
    clk_put(clk);
}

MODULE("sleepfix", sleepfix_init, sleepfix_exit,
       "Keeps gpc_dvfs_clk on for suspend");
