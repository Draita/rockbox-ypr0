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
#include "imx37.h"
#include "ccm-imx37.h"
#include "string.h"
#include "ramlog.h"
/* The test program for the pin has no sound */
#if !defined(PCM_YPR0N_SDMA) && !defined(YPR0N_PIN_PROBE)
#define FEED_SOUND
#include "pcm-ypr0n.h"
#endif

/* Only in a build with YPR0N_CPUFREQ. The two points of Samsung's kernel (table
 * at 0xc022e578) with its registers, values and order (set_cpu_freq 0xc0036084,
 * _clk_cpu_set_rate 0xc0025cac to 0xc0025d1c). Nothing else runs from PLL1, and
 * the timer has its own 24 MHz, so only the CPU changes its speed. */
#define CCM_CCSR        REG32(CCM_BASE_ADDR + 0x0c)
#define CCM_CACRR       REG32(CCM_BASE_ADDR + 0x10)
#define CCM_CBCDR6      REG32(CCM_BASE_ADDR + 0x28)
#define CCM_CSCMR1      REG32(CCM_BASE_ADDR + 0x34)
#define CCSR_PLL1_STEP  (1 << 2)        /* CPU on the 24 MHz crystal */
#define CCSR_STEP_SEL   (3 << 7)        /* 0: it is the crystal itself */
#define PLL_CTL         REG32(PLL1_BASE_ADDR + 0x00)
#define PLL_OP          REG32(PLL1_BASE_ADDR + 0x08)
#define PLL_MFD         REG32(PLL1_BASE_ADDR + 0x0c)
#define PLL_MFN         REG32(PLL1_BASE_ADDR + 0x10)
#define CTL_LOCKED      (1 << 0)
#define CTL_RESTART     (1 << 4)
#define CTL_ENABLE      (1 << 5)
#define CTL_EXPECTED    0x1222          /* without LOCKED and RESTART */
#define GPIO1_DR        REG32(GPIO1_BASE_ADDR + 0x00)
#define GPIO1_GDIR      REG32(GPIO1_BASE_ADDR + 0x04)
#define GPIO1_PSR       REG32(GPIO1_BASE_ADDR + 0x08)
#define VOLTAGE_PIN     (1u << 9)       /* high 1.05 V, low 0.85 V */

#ifdef YPR0N_PIN_PROBE
/* A test program has only one speed otherwise */
long cpu_frequency = CPU_FREQ;
#endif

static const struct point { long hz; uint32_t op, mfd, mfn; }
    slow = { CPUFREQ_NORMAL, 8 << 4 | 3, 2,  1  },
    fast = { CPUFREQ_MAX,    5 << 4 | 0, 23, 13 };

static bool stay_fast;      /* something was wrong, or it is about to end */

static void problem(const char *what)
{
    static bool said;

    if (!said)
        ramlog_printf("cpu speed: %s, CPU at %u, stays fast from now on", what,
                      ccm_get_arm());
    said = true;
    stay_fast = true;
}

static void set_voltage(bool high)
{
    /* Interrupts use other pins of it, and wdt_tick() can make it fast */
    int oldlevel = disable_irq_save();
    if (high)
        GPIO1_DR |= VOLTAGE_PIN;
    else if (cpu_frequency == slow.hz)
        GPIO1_DR &= ~VOLTAGE_PIN;
    restore_irq(oldlevel);
}

/* The PLL needs about 100 us, as long as the sound's FIFO lasts, and meanwhile
 * the CPU is too slow for the usual interrupts. So they are off, set_pll()
 * feeds the sound, and this waits until there is enough to feed. */
static int irq_off_with_sound(void)
{
#ifdef FEED_SOUND
    for (int i = 0; i < 100; i++)
    {
        int oldlevel = disable_irq_save();
        if (pcm_ypr0n_can_wait())
            return oldlevel;
        restore_irq(oldlevel);
        udelay(10);
    }
#endif
    return disable_irq_save();
}

/* If this fails the CPU stays at its old speed or on the 24 MHz crystal, which
 * either voltage is enough for */
static bool set_pll(const struct point *p)
{
    const char *error = NULL;
    int oldlevel = irq_off_with_sound();

    /* wdt_tick() can have come in before that, and it stays fast then */
    if (p == &slow && stay_fast)
    {
        restore_irq(oldlevel);
        return false;
    }

    /* This is what GPIO1 was told, not the pin. PSR can't tell either: on a
     * player it doesn't follow the outputs (hardware report, c3f84000 on). */
    if (p == &fast && !(GPIO1_DR & VOLTAGE_PIN))
        error = "voltage pin isn't set";
    else
    {
        CCM_CCSR |= CCSR_PLL1_STEP;
        if (!(CCM_CCSR & CCSR_PLL1_STEP))
            error = "CPU stays on its PLL";
    }

    if (!error)
    {
        PLL_CTL &= ~CTL_ENABLE;
        PLL_OP = p->op;
        PLL_MFD = p->mfd;
        PLL_MFN = p->mfn;
        uint32_t ctl = PLL_CTL;
        PLL_CTL = ctl | CTL_ENABLE;
        PLL_CTL = ctl | CTL_ENABLE | CTL_RESTART;

        /* The lock bit may still be the old one at first. The count is for a
         * timer that stands still. */
        unsigned long start = usec_timer(), us = 0;
        for (int i = 0; i < 100000 && us < 10000 &&
                        (us < 100 || !(PLL_CTL & CTL_LOCKED)); i++)
        {
#ifdef FEED_SOUND
            pcm_ypr0n_feed();
#endif
            us = usec_timer() - start;
        }

        if (!(PLL_CTL & CTL_LOCKED))
            error = "PLL doesn't lock";
        else if (PLL_OP != p->op || PLL_MFD != p->mfd || PLL_MFN != p->mfn ||
                 ccm_get_pll(1) != (unsigned long)p->hz)
            error = "PLL has another setting";
        else
            CCM_CCSR &= ~CCSR_PLL1_STEP;
    }

    cpu_frequency = ccm_get_arm();
    restore_irq(oldlevel);
    if (error)
        problem(error);
    return !error;
}

/* Everything as Linux and MBoot leave it, and nothing but the CPU on PLL1. Or
 * hands off. */
static bool state_is_known(void)
{
    uint32_t sources = CCM_CSCMR1;

    return (PLL_CTL & ~CTL_RESTART) == (CTL_EXPECTED | CTL_LOCKED) &&
           PLL_OP == fast.op && PLL_MFD == fast.mfd && PLL_MFN == fast.mfn &&
           !(CCM_CCSR & (CCSR_PLL1_STEP | CCSR_STEP_SEL)) &&
           !(CCM_CACRR & 7) &&
           !(CCM_CBCDR6 & (1 << 4)) &&      /* the buses run from PLL2 */
           (sources >> 4 & 3) &&            /* SPI */
           (sources >> 12 & 3) &&           /* SSI2 */
           (sources >> 20 & 3) &&           /* card */
           (GPIO1_GDIR & VOLTAGE_PIN) && (GPIO1_DR & VOLTAGE_PIN);
}

/* 0 is for a crash, a restart and power off: fast, and it stays that way. From
 * any context then, also in the middle of another call. */
static void set_frequency(long frequency)
{
    static bool for_good;

    if (for_good)   /* also if this is what crashed */
        return;
    if (frequency == 0)
        for_good = stay_fast = true;

    if (frequency == slow.hz && !stay_fast)
    {
        if (cpu_frequency == slow.hz)
            return;
        /* MBoot leaves PLL2 there, 665 MHz! The kernel clears it at its start
         * (0xc000b910). Nothing uses it while the CPU is on PLL1. */
        if (!(CCM_CCSR & CCSR_PLL1_STEP) && (CCM_CCSR & CCSR_STEP_SEL))
            CCM_CCSR &= ~CCSR_STEP_SEL;
        if (!state_is_known())
            problem("clocks not as expected");
        else if (set_pll(&slow))
        {
            set_voltage(false);
            return;
        }
    }

    if (cpu_frequency != fast.hz)
    {
        set_voltage(true);
        /* The kernel waits a nominal 100 us (set_cpu_freq, 0xc0036084); at
         * 200 MHz that is really about 266 us, so this is the same. */
        udelay(300);
        for (int i = 0; i < 3 && !set_pll(&fast); i++);
    }
}

#ifndef YPR0N_PIN_PROBE
/* Going fast for good sets for_good first and the voltage after it: an
 * interrupt in between that also calls this with 0 (a restart) would find
 * it set and not raise the voltage. So not with interrupts on. */
void set_cpu_frequency(long frequency)
{
    if (frequency != 0)
    {
        set_frequency(frequency);
        return;
    }
    int oldlevel = disable_irq_save();
    set_frequency(0);
    restore_irq(oldlevel);
}
#endif

#ifdef YPR0N_PIN_PROBE
/* What does the regulator get after a reset, before MBoot drives the pin? At
 * 200 MHz, which either voltage is enough for, and with the output "high" all
 * the time. The pin is EIM_RW (mux +0x68, pad +0x2c8, MBoot sets them to 3 and
 * 4). Two ways, each for 25 us at most, then it is driven high again:
 * 0: an input, for if a reset only clears GPIO1
 * 1: first 5 us with function 0, EIM_RW itself, for if the pad is reset too.
 *    That can't be read, but what is left on the line right after it can. */
#define PIN_MUX         REG32(IOMUXC_BASE_ADDR + 0x68)
#define PIN_PAD         REG32(IOMUXC_BASE_ADDR + 0x2c8)

const char *cpufreq_pin_probe(struct pin_probe *r)
{
    memset(r, 0, sizeof (*r));
    r->mux = PIN_MUX;
    r->pad = PIN_PAD;
    if ((r->mux & 7) != 3)
        return "the pin has another function";
    if (!state_is_known())
        return "clocks not as expected";
    if (!set_pll(&slow))
    {
        set_frequency(CPUFREQ_MAX);
        return "stays fast";
    }

    int oldlevel = disable_irq_save();
    const uint32_t dir = GPIO1_GDIR;
    r->hz = ccm_get_arm();
    r->driven = GPIO1_PSR & VOLTAGE_PIN;
    /* The first round changes nothing: all is in the cache after it */
    for (int round = -1; round < 2 && r->hz == slow.hz; round++)
    {
        const uint32_t pin = round < 0 ? 0 : VOLTAGE_PIN;
        unsigned long start, us = 0;
        uint32_t first, level;

        PIN_MUX = round == 1 ? r->mux & ~7u : r->mux;
        if (round != 0)
            udelay(5);
        GPIO1_GDIR = dir & ~pin;
        PIN_MUX = r->mux;
        first = level = GPIO1_PSR;
        start = usec_timer();
        /* The count is for a timer that stands still */
        for (int i = 0; i < 1000 && (level & pin) && us < 20; i++)
        {
            level = GPIO1_PSR;
            us = usec_timer() - start;
        }
        GPIO1_GDIR = dir;
        if (pin)
        {
            r->way[round].first = first & pin;
            r->way[round].last = level & pin;
            r->way[round].us = us;
            udelay(50);
        }
    }
    r->back = (GPIO1_GDIR & VOLTAGE_PIN) && (GPIO1_DR & VOLTAGE_PIN) &&
              PIN_MUX == r->mux;
    restore_irq(oldlevel);

    /* Waits 300 us first, and wants the pin set */
    if (r->back)
        set_frequency(CPUFREQ_MAX);
    r->hz_after = ccm_get_arm();
    return !r->back ? "the pin isn't driven again, stays at 200 MHz" : NULL;
}
#endif
