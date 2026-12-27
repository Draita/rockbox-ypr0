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
#include "blackbox-ypr0n.h"

/* Formulas as in the BSP's clock.c and crm_regs.h. This file never writes to a
 * PLL or a divider, only to the clock gates and one bit of CCDR. */
#define CCM_CCDR            REG32(CCM_BASE_ADDR + 0x04)
#define CCDR_LOAD_DIVIDERS  (1 << 0)    /* clears itself, never set here */
#define CCDR_IPU_HS_MASK    (1 << 17)
#define CCM_CCSR            REG32(CCM_BASE_ADDR + 0x0c)
#define CCM_CACRR           REG32(CCM_BASE_ADDR + 0x10)
#define CCM_CBCDR2          REG32(CCM_BASE_ADDR + 0x18)
#define CCM_CBCDR6          REG32(CCM_BASE_ADDR + 0x28)
#define CCM_CAMR            REG32(CCM_BASE_ADDR + 0x30)
#define CCM_CSCMR1          REG32(CCM_BASE_ADDR + 0x34)
#define CCM_CCGR(n)         REG32(CCM_BASE_ADDR + 0x88 + 4 * (n))

#define OSC_HZ              24000000
#define NUM_GATES           (6 * 16)

static unsigned char gate_count[NUM_GATES];     /* users of each gate */
static unsigned char gate_was[NUM_GATES];       /* setting before the first */

bool ccm_gate_is_on(int gate)
{
    return (unsigned)gate < NUM_GATES &&
           (CCM_CCGR(gate / 16) >> (gate % 16 * 2) & 3) != 0;
}

void ccm_gate(int gate, bool on)
{
    if ((unsigned)gate >= NUM_GATES)
        return;

    int shift = gate % 16 * 2;
    int oldlevel = disable_irq_save();
    uint32_t reg = CCM_CCGR(gate / 16);

    if (on)
    {
        if (gate_count[gate]++ == 0)
        {
            gate_was[gate] = reg >> shift & 3;
            box_event(BOX_GATE, gate | 0x100,
                      (uintptr_t)__builtin_return_address(0));
            CCM_CCGR(gate / 16) = reg | 3u << shift;
            /* Read back: the clock runs before anything touches its block,
             * which may be on the other peripheral bus */
            (void)CCM_CCGR(gate / 16);
        }
    }
    else if (gate_count[gate] && --gate_count[gate] == 0)
    {
        box_event(BOX_GATE, gate, (uintptr_t)__builtin_return_address(0));
        CCM_CCGR(gate / 16) = (reg & ~(3u << shift)) |
                              (uint32_t)gate_was[gate] << shift;
    }

    restore_irq(oldlevel);
}

void ccm_ipu_handshake(bool on)
{
    int oldlevel = disable_irq_save();
    uint32_t reg = CCM_CCDR & ~CCDR_LOAD_DIVIDERS;

    if (!(reg & CCDR_IPU_HS_MASK) != on)
    {
        box_text(on ? "ipu hs 1" : "ipu hs 0");
        CCM_CCDR = reg ^ CCDR_IPU_HS_MASK;
    }
    restore_irq(oldlevel);
}

bool ccm_ipu_has_handshake(void)
{
    return !(CCM_CCDR & CCDR_IPU_HS_MASK);
}

unsigned int ccm_get_pll(int pll)
{
    static const unsigned int bases[] =
        { PLL1_BASE_ADDR, PLL2_BASE_ADDR, PLL3_BASE_ADDR };

    if (pll < 1 || pll > 3)
        return 0;

    unsigned int base = bases[pll - 1];
    uint32_t ctl = REG32(base);
    /* A second set of dividers is in use when HFSM is set */
    unsigned int set = ctl & (1 << 7) ? 0x1c : 0x08;
    uint32_t op  = REG32(base + set);
    uint32_t mfd = REG32(base + (ctl & (1 << 7) ? 0x20 : 0x0c)) & 0x07ffffff;
    int32_t  mfn = REG32(base + (ctl & (1 << 7) ? 0x24 : 0x10)) & 0x07ffffff;
    int mfi = MAX((op >> 4) & 0xf, 5);

    if (mfn >= 0x04000000)
        mfn -= 0x08000000;

    long long ref = 2ll * OSC_HZ * (ctl & (1 << 12) ? 2 : 1) / ((op & 0xf) + 1);
    return ref * mfi + ref * mfn / (long long)(mfd + 1);
}

/* The switches behind the PLLs */
static unsigned int get_pll1_sw(void)
{
    uint32_t ccsr = CCM_CCSR;

    if (!(ccsr & (1 << 2)))
        return ccm_get_pll(1);

    switch (ccsr >> 7 & 3)
    {
    case 2:
        return ccm_get_pll(2) / ((ccsr >> 5 & 3) + 1);
    case 3:
        return ccm_get_pll(3) / ((ccsr >> 3 & 3) + 1);
    default:
        return OSC_HZ;
    }
}

static unsigned int get_main_bus(void)
{
    if (!(CCM_CBCDR6 & (1 << 4)))
        return ccm_get_pll(2);

    switch (CCM_CAMR >> 12 & 3)
    {
    case 0:
        return get_pll1_sw();
    case 1:
        return ccm_get_pll(3);
    default:
        return OSC_HZ;
    }
}

unsigned int ccm_get_arm(void)
{
    return get_pll1_sw() / ((CCM_CACRR & 7) + 1);
}

unsigned int ccm_get_ahb(void)
{
    return get_main_bus() / ((CCM_CBCDR2 >> 10 & 7) + 1);
}

unsigned int ccm_get_ipg(void)
{
    return ccm_get_ahb() / ((CCM_CBCDR2 >> 8 & 3) + 1);
}

unsigned int ccm_get_perclk(void)
{
    uint32_t sel = CCM_CSCMR1;

    if (sel & (1 << 18))
        return ccm_get_ipg();

    uint32_t div = CCM_CBCDR2;
    return (sel & (1 << 2) ? OSC_HZ : get_main_bus()) /
           (((div >> 6 & 3) + 1) * ((div >> 3 & 7) + 1) * ((div & 7) + 1));
}
