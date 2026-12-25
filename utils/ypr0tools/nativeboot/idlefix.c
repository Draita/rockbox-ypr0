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
/* Lets the CPU core rest when Linux has nothing to do.
 *
 * The kernel's own idle routine never does that: mxc_clocks_init (c000b914)
 * sets mxc_jtag_enabled and arch_idle (c0023b50) returns at once when it is
 * set, so that the idle loop spins. Clearing the flag would start a wait mode
 * with the power of the core off, which never ran on this player. This is a
 * plain WFI instead: the core stops its own clock until the next interrupt, and
 * the clock controller and the ARM platform stay out of it. They only do that
 * when they are set to 'run', which is checked before every WFI and never
 * changed: the kernel leaves them at 'stop' after a suspend (c0023b14).
 *
 * The power controller (GPC) can't be asked: its clock is off while Linux
 * runs, and then the bus may hang. Linux only sets it to switch off the core
 * in the same function that takes the clock controller out of 'run'. */

#include "kmod.h"

/* struct kernel_param: 5 words, as __param_dsp_map c0224438 */
struct kernel_param
{
    const char *name;
    u16 perm, flags;
    int (*set)(const char *val, struct kernel_param *kp);
    int (*get)(char *buf, struct kernel_param *kp);
    void *arg;
};

extern void (*pm_idle)(void);
extern volatile unsigned long jiffies;      /* 100 per second */
int sprintf(char *buf, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#define PLAT_LPC    (*(volatile u32 *)0xfa004014)   /* 0xb0404014 */
#define CCM_CLPCR   (*(volatile u32 *)0xfc28c074)   /* 0xe3f8c074 */
#define GPT_CNT     (*(volatile u32 *)0xfc0a0024)   /* as mxc_gpt_read */
#define GPT_PER_MS  8000                            /* mxc_init_time c000c5a8 */

#define hlt_counter     (*(volatile int *)0xc0243424)
#define cpu_v6_do_idle  ((void (*)(void))0xc0022804)

static const struct kernel_word words[] =
{
    /* cpu_idle: reads pm_idle again after every schedule() and calls it with
     * interrupts on, until need_resched */
    { 0xc001be8c, 0xe59f3044 }, { 0xc001be94, 0xe5934008 },
    { 0xc001beac, 0xe12fff34 }, { 0xc001bec8, 0xeb062245 },
    { 0xc001bed4, 0xeaffffec }, { 0xc001bed8, 0xc0243424 },
    /* default_idle: hlt_counter, need_resched */
    { 0xc001c0e8, 0xe3c23d7f }, { 0xc001c0f4, 0xe3130002 },
    { 0xc001c0fc, 0xeb001e93 }, { 0xc001c108, 0xc0243424 },
    /* arch_idle: returns when mxc_jtag_enabled is set */
    { 0xc0023b64, 0xe3530000 }, { 0xc0023b68, 0x189da830 },
    { 0xc0023ba8, 0xc02437d0 },
    /* cpu_v6_do_idle: WFI and return */
    { 0xc0022804, 0xee071f90 }, { 0xc0022808, 0xe1a0f00e },
    /* mxc_cpu_lp_set: ARM platform and CCM are mapped here */
    { 0xc0023b38, 0xfa004000 }, { 0xc0023b40, 0xfc28c000 },
    /* mxc_gpt_read */
    { 0xc002f2c8, 0xe5930024 }, { 0xc002f2d4, 0xfc0a0000 },
};

static u32 start, rests, rest_ms, rest_ticks, refused;
static u32 clpcr, lpc = ~0u;    /* as last read; lpc only if clpcr is 'run' */

/* 'run': no wait or stop mode in CCM, no low power in the ARM platform. There
 * is no clock for the platform's registers in the kernel's table; it reads
 * them as they are (c0023a4c). */
static int only_core_clock(void)
{
    clpcr = CCM_CLPCR;
    if (clpcr & 3)
        return 0;
    lpc = PLAT_LPC;
    return !(lpc & 1 << 16);
}

/* As default_idle c001c0c0. A pending interrupt ends WFI also while it is
 * masked, so one that comes after the check isn't missed. */
static void idlefix_idle(void)
{
    u32 *thread_flags, t;

    if (hlt_counter)
        return;
    asm volatile ("cpsid i" : : : "memory");
    asm volatile ("bic %0, sp, #8128\n bic %0, %0, #63" : "=r" (thread_flags));
    if (!(*(volatile u32 *)thread_flags & 2))   /* TIF_NEED_RESCHED */
    {
        if (only_core_clock())
        {
            t = GPT_CNT;
            /* cpu_v6_do_idle has no barrier: let all writes finish first */
            asm volatile ("mcr p15, 0, %0, c7, c10, 4" : : "r" (0) : "memory");
            cpu_v6_do_idle();
            rest_ticks += GPT_CNT - t;
            rest_ms += rest_ticks / GPT_PER_MS;
            rest_ticks %= GPT_PER_MS;
            rests++;
        }
        else
            refused++;
    }
    asm volatile ("cpsie i" : : : "memory");
}

/* /sys/module/idlefix/parameters/stats, read only */
static int stats_get(char *buf, struct kernel_param *kp)
{
    (void)kp;
    return sprintf(buf, "rests %u, %u of %u ms, refused %u, "
                   "CLPCR %08x LPC %08x", rests, rest_ms,
                   (u32)(jiffies - start) * 10, refused,
                   clpcr, lpc);
}

static const char stats_name[] = "stats";
static struct kernel_param stats_param
    __attribute__((section("__param"), used, aligned(4))) =
    { stats_name, 0444, 0, 0, stats_get, 0 };

static int idlefix_init(void)
{
    if (!kernel_ok(words, sizeof words / sizeof *words))
        return -ENODEV;
    if (pm_idle)
        return -EBUSY;
    if (!only_core_clock())
    {
        printk("<3>idlefix: not in run mode: CLPCR %08x LPC %08x\n",
               clpcr, lpc);
        return -EIO;
    }
    start = jiffies;
    pm_idle = idlefix_idle;
    printk("<6>idlefix: CLPCR %08x LPC %08x\n", clpcr, lpc);
    return 0;
}

/* There is one CPU. While this runs, the idle task is inside the schedule()
 * of cpu_idle, never in idlefix_idle(): it runs with preemption off. It reads
 * pm_idle again behind that call, so the module can go away at once. */
static void idlefix_exit(void)
{
    pm_idle = 0;
}

MODULE("idlefix", idlefix_init, idlefix_exit,
       "WFI while Linux is idle");
