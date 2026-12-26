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

/* Stage 8 of the test program: does the USB block answer? */

#include "config.h"

#ifdef YPR0N_USB_HW
#ifdef BOOTLOADER

#include "system.h"
#include "kernel.h"
#include "gpio-imx37.h"
#include "usb-phy-imx37-internal.h"
#include "console-ypr0n.h"
#include "ypr0n-stages.h"

/* Nothing is written to the block itself, so the PHY keeps sleeping and a PC
 * sees nothing. Each line is in the RAM log before the step it is about: after
 * a hang the last one tells where. */
int stage_usb(void)
{
    static const uint16_t regs[] =
        { 0x000, 0x124, 0x600, 0x604, 0x608, 0x60c };
    const uint32_t pll = PLL3_CTL;
    uint32_t was[6];
    int bad = 0;

    con_printf("Cable %s\n", gpio_read(1, 26) ? "in" : "out");
    con_printf("PLL3 %08lx CSCMR1 %08lx\n", (unsigned long)pll,
               (unsigned long)CCM_CSCMR1);
    for (int i = 0; i < 6; i++)
    {
        was[i] = REG32(CCM_BASE_ADDR + 0x88 + 4 * i);
        con_printf("CCGR%d %08lx\n", i, (unsigned long)was[i]);
    }

    con_printf("Clocks on...\n");
    const char *why = usb_phy_clocks_on();
    if (why)
    {
        con_printf("BAD: %s\n", why);
        return -1;
    }
    con_printf("PLL3 %08lx\n", (unsigned long)PLL3_CTL);

    for (unsigned int i = 0; i < ARRAYLEN(regs); i++)
    {
        con_printf("+%03x ", regs[i]);
        con_printf("%08lx\n", (unsigned long)USB_REG(regs[i]));
    }
    uint32_t params = USB_DCCPARAMS;

    con_printf("Clocks off...\n");
    for (int i = ARRAYLEN(gates) - 1; i >= 0; i--)
        ccm_gate(gates[i], false);
    usb_phy_pll3_run(false);

    for (int i = 0; i < 6; i++)
        bad += was[i] != REG32(CCM_BASE_ADDR + 0x88 + 4 * i);
    /* the lock may take a moment to go */
    bad += (pll ^ PLL3_CTL) & ~PLL_LOCKED ? 1 : 0;
    con_printf("%s: all as it was\n", bad ? "BAD" : "ok");

    if (!(params & DCC_DEVICE) || (params & DCC_ENDPOINTS) < USB_NUM_ENDPOINTS)
    {
        con_printf("BAD: not the expected core\n");
        bad++;
    }
    return -bad;
}

#endif /* BOOTLOADER */
#endif /* YPR0N_USB_HW */
