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
#include "tzic-imx37.h"
#include "blackbox-ypr0n.h"

/* The i.MX37 has a TZIC: 128 inputs, no vector register. Set up as Linux does
 * (kernel 0xc000cbec). The hardware priorities are not used, irq_handler()
 * picks the most urgent of what is pending. */
#define TZIC_INTCNTL        REG32(TZIC_BASE_ADDR + 0x000)
#define TZIC_PRIOMASK       REG32(TZIC_BASE_ADDR + 0x00c)
#define TZIC_SYNCCTRL       REG32(TZIC_BASE_ADDR + 0x010)
#define TZIC_INTSEC(n)      REG32(TZIC_BASE_ADDR + 0x080 + 4 * (n))
#define TZIC_ENSET(n)       REG32(TZIC_BASE_ADDR + 0x100 + 4 * (n))
#define TZIC_ENCLEAR(n)     REG32(TZIC_BASE_ADDR + 0x180 + 4 * (n))
#define TZIC_HIPND(n)       REG32(TZIC_BASE_ADDR + 0xd80 + 4 * (n))

static void (*handlers[TZIC_NUM_INTS])(void);
static unsigned char priorities[TZIC_NUM_INTS];

void tzic_init(void)
{
    TZIC_INTCNTL = 0x80010001;
    TZIC_PRIOMASK = 0x1f;
    TZIC_SYNCCTRL = 2;

    for (int i = 0; i < TZIC_NUM_INTS / 32; i++)
    {
        TZIC_INTSEC(i) = 0xffffffff;
        TZIC_ENCLEAR(i) = 0xffffffff;
    }
}

void tzic_enable_int(int irq, int prio, void (*fn)(void))
{
    if ((unsigned)irq >= TZIC_NUM_INTS || fn == NULL)
        return;

    int oldlevel = disable_irq_save();
    handlers[irq] = fn;
    priorities[irq] = prio;
    TZIC_ENSET(irq / 32) = 1u << (irq % 32);
    restore_irq(oldlevel);
}

void tzic_disable_int(int irq)
{
    if ((unsigned)irq >= TZIC_NUM_INTS)
        return;

    int oldlevel = disable_irq_save();
    TZIC_ENCLEAR(irq / 32) = 1u << (irq % 32);
    /* Make sure it can't come any more before the handler goes */
    (void)TZIC_ENCLEAR(irq / 32);
    handlers[irq] = NULL;
    restore_irq(oldlevel);
}

/* From the IRQ vector. One interrupt per entry: if more are pending the CPU
 * comes straight back, and then looks at the priorities again. */
void __attribute__((interrupt("IRQ"))) irq_handler(void)
{
    int best = -1;

    for (int i = 0; i < TZIC_NUM_INTS / 32; i++)
    {
        uint32_t pending = TZIC_HIPND(i);
        while (pending)
        {
            int irq = i * 32 + find_first_set_bit(pending);
            pending &= pending - 1;
            if (best < 0 || priorities[irq] < priorities[best])
                best = irq;
        }
    }

    if (best < 0)
        return;

#ifdef YPR0N_BOX
    box_irq(best, true);
#endif
    if (handlers[best])
        handlers[best]();
    else    /* nobody asked for it, it would come back for ever */
        TZIC_ENCLEAR(best / 32) = 1u << (best % 32);
#ifdef YPR0N_BOX
    box_irq(best, false);
#endif
}
