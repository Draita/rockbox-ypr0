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
#include "tzic-imx37.h"
#include "blackbox-ypr0n.h"

/* The GPT counts microseconds for ever and wraps around after 71 minutes.
 * Compare register 1 makes the tick, register 2 the alarm. The two EPITs are
 * not used: which clock gates they need is not known. */
#define GPT_CR      REG32(GPT1_BASE_ADDR + 0x00)
#define GPT_PR      REG32(GPT1_BASE_ADDR + 0x04)
#define GPT_SR      REG32(GPT1_BASE_ADDR + 0x08)
#define GPT_IR      REG32(GPT1_BASE_ADDR + 0x0c)
#define GPT_OCR1    REG32(GPT1_BASE_ADDR + 0x10)
#define GPT_OCR2    REG32(GPT1_BASE_ADDR + 0x14)

#define GPT_CR_EN       (1 << 0)
#define GPT_CR_ENMOD    (1 << 1)
#define GPT_CR_WAITEN   (1 << 3)
#define GPT_CR_CLKSRC_PERCLK (2 << 6)
#define GPT_CR_FRR      (1 << 9)
#define GPT_CR_SWR      (1 << 15)

#define GPT_OF1         (1 << 0)    /* in SR and IR */
#define GPT_OF2         (1 << 1)
#define GPT_ALL         0x3f

static uint32_t tick_us;
static void (*alarm_fn)(void);

static void gpt_isr(void)
{
    uint32_t status = GPT_SR & GPT_IR;

    /* First: the user timer is the more urgent of the two */
    if (status & GPT_OF2)
    {
        void (*fn)(void) = alarm_fn;
        alarm_fn = NULL;
        GPT_IR &= ~GPT_OF2;
        GPT_SR = GPT_OF2;
        if (fn)
            fn();
    }

    if (status & GPT_OF1)
    {
        GPT_SR = GPT_OF1;
        /* If interrupts were off for a long time, catch up. More than a second
         * can only be a pause of the timer itself: start afresh. */
        uint32_t next = GPT_OCR1;
        int32_t late = GPTCNT - next;
        if (late < 0)
            return; /* left over from an earlier compare value */
        if (late > 1000000)
            next = GPTCNT;
        do
        {
            next += tick_us;
            GPT_OCR1 = next;
#ifdef YPR0N_BOX
            box_tick();
#endif
            call_tick_tasks();
        }
        while ((int32_t)(next - GPTCNT) <= 0);
    }
}

void gpt_start(void)
{
    ccm_gate(CG_GPT_IPG, true);
    ccm_gate(CG_GPT, true);

    GPT_IR = 0;
    GPT_CR = 0;
    GPT_CR = GPT_CR_SWR;
    for (int i = 0; i < 100000 && (GPT_CR & GPT_CR_SWR); i++);

    /* The same clock as Linux uses (kernel 0xc000c56c) */
    GPT_CR = GPT_CR_FRR | GPT_CR_CLKSRC_PERCLK | GPT_CR_WAITEN | GPT_CR_ENMOD;
    GPT_PR = MAX(ccm_get_perclk() / 1000000, 1) - 1;
    GPT_SR = GPT_ALL;
    GPT_CR |= GPT_CR_EN;
}

void tick_start(unsigned int interval_in_ms)
{
    int oldlevel = disable_irq_save();
    tick_us = interval_in_ms * 1000;
    GPT_OCR1 = GPTCNT + tick_us;
    GPT_SR = GPT_OF1;
    GPT_IR |= GPT_OF1;
    tzic_enable_int(INT_GPT, INT_PRIO_DEFAULT, gpt_isr);
    restore_irq(oldlevel);
}

void gpt_set_alarm(uint32_t at, void (*fn)(void))
{
    int oldlevel = disable_irq_save();

    GPT_IR &= ~GPT_OF2;
    alarm_fn = fn;

    if (fn)
    {
        /* The compare only fires when the counter gets there, so never set it
         * in the past */
        GPT_OCR2 = at;
        GPT_SR = GPT_OF2;
        while ((int32_t)(GPT_OCR2 - GPTCNT) <= 1 && !(GPT_SR & GPT_OF2))
            GPT_OCR2 = GPTCNT + 3;
        GPT_IR |= GPT_OF2;
    }

    restore_irq(oldlevel);
}
