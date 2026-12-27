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

/*
 * The clocks and the PHY of the USB block of the i.MX37: what usb-ypr0n.c needs
 * before the core can be used, and what it gives back afterwards.
 *
 * The registers are written in the order that was recorded from Samsung's
 * kernel (usbotg_init_ext, 0xc0028984, and usbotg_init, 0xc003494c). There is
 * no manual: what the bits of +0x600 to +0x60c do is not known.
 */

#include "config.h"

#ifdef YPR0N_USB_HW

#include "system.h"
#include "kernel.h"
#include "ccm-imx37.h"
#include "ramlog.h"
#include "usb-phy-imx37.h"
#include "usb-phy-imx37-internal.h"

/** Clocks **/

/*
 * The one exception to "nobody writes to a PLL". The core's first clock,
 * CG_USB, comes from PLL3. Started from Linux it is off: Samsung's kernel has
 * it on for the first 0.1 s of USB, and also around each access to the card,
 * hundreds of times per start (0xc0023f90, 0xc0155324).
 *
 * Only bit 5 changes, the frequency stays as MBoot set it. If it is off, nothing
 * can be running from it (sd-ypr0n.c has then chosen PLL2 for the card), so it
 * may go off again afterwards. Started without Linux it is on, for the card and
 * the screen's SPI: then it is left alone, and stays on.
 */
bool usb_phy_pll3_run(bool on)
{
    static bool ours;

    if (!on)
    {
        if (ours)
            PLL3_CTL &= ~PLL_ON;
        ours = false;
        return true;
    }

    if (!(PLL3_CTL & PLL_ON))
    {
        ours = true;
        PLL3_CTL |= PLL_ON;
    }

    /* Samsung waits without a limit. 0.1 ms is usual for such a PLL. */
    for (int i = 0; i < 1000; i++)
    {
        if (PLL3_CTL & PLL_LOCKED)
            return true;
        udelay(10);
    }

    usb_phy_pll3_run(false);
    return false;
}


/*
 * MBoot leaves the PHY on PLL3 with all gates open. Samsung's kernel puts it on
 * the crystal once, at its start (0xc000baa4 calls 0xc00254d8), a while after it
 * closed the gates of the PHY, the core and the core's bus (0xc000b8d8,
 * 0xc000b8f4). The same here, so that nothing sees the clock change. PLL3 isn't
 * stopped, as others run from it. The bit only feeds usb_phy_clk (0xc022b7f4),
 * and is never set again.
 *
 * Not by ccm_gate(): that puts a gate back as it was, and these were open.
 */
static bool phy_to_crystal(void)
{
    const uint32_t phy = GATE_BITS(CG_USB_PHY);
    const uint32_t core = GATE_BITS(CG_USB_AHB) | GATE_BITS(CG_USB);
    int oldlevel = disable_irq_save();
    uint32_t sel = CCM_CSCMR1;
    bool good = true;

    if (sel & PHY_FROM_PLL3)
    {
        uint32_t ccgr0 = CCM_CCGR0, ccgr2 = CCM_CCGR2;

        CCM_CCGR2 = ccgr2 & ~core;
        CCM_CCGR0 = ccgr0 & ~phy;
        good = CCM_CCGR2 == (ccgr2 & ~core) && CCM_CCGR0 == (ccgr0 & ~phy);
        if (good)
        {
            CCM_CSCMR1 = sel & ~PHY_FROM_PLL3;
            good = CCM_CSCMR1 == (sel & ~PHY_FROM_PLL3);
        }
        CCM_CCGR0 = ccgr0;
        CCM_CCGR2 = ccgr2;
        good = CCM_CCGR0 == ccgr0 && CCM_CCGR2 == ccgr2 && good;
    }
    restore_irq(oldlevel);
    return good;
}

const char *usb_phy_clocks_on(void)
{
    if (!phy_to_crystal())
        return "PHY stays on PLL3";
    if (!usb_phy_pll3_run(true))
        return "PLL3 does not lock";
    for (unsigned int i = 0; i < ARRAYLEN(gates); i++)
        ccm_gate(gates[i], true);
    return NULL;
}

#if !defined(BOOTLOADER) || defined(HAVE_BOOTLOADER_USB_MODE)

static bool cmd_clears(uint32_t bit)
{
    for (int i = 0; i < 10000; i++)
    {
        if (!(USB_CMD & bit))
            return true;
        udelay(1);
    }
    return false;
}

static const char *core_stop_and_reset(void)
{
    USB_CMD &= ~CMD_RUN;
    if (!cmd_clears(CMD_RUN))
        return "does not stop";
    USB_CMD |= CMD_RESET;
    if (!cmd_clears(CMD_RESET))
        return "does not reset";
    return NULL;
}

/* usbotg_init, up to its msleep(100) */
static const char *phy_start(void)
{
    const char *why;

    USB_PORTSC &= ~PORTSC_PHY_SLEEP;
    if ((why = core_stop_and_reset()))
        return why;
    USB_REG(0x600) &= ~0x00000800;
    USB_REG(0x600) &= ~0x00000008;
    USB_REG(0x600) |= 0x00002000;
    USB_REG(0x600) &= ~0x01000000;
    USB_PORTSC &= ~0xc0000000;          /* the PHY is UTMI */
    USB_REG(0x60c) &= ~0x00180000;
    USB_REG(0x60c) = USB_REG(0x60c);    /* so it does */
    if ((why = core_stop_and_reset()))
        return why;
    sleep(HZ/10);
    return NULL;
}

void usb_phy_core_off(void)
{
    USB_PORTSC |= PORTSC_PHY_SLEEP;
    for (int i = ARRAYLEN(gates) - 1; i > 0; i--)
        ccm_gate(gates[i], false);
}

const char *usb_phy_core_on(void)
{
    const char *why = usb_phy_clocks_on();
    if (why)
        return why;

    why = phy_start();
    ccm_gate(CG_USB, false);
    usb_phy_pll3_run(false);

    if (!why)
    {
        USB_REG(0x608) &= ~0x00800000;
        USB_REG(0x608) &= ~0x01000000;
        USB_PORTSC |= PORTSC_PHY_SLEEP;
        USB_PORTSC &= ~PORTSC_PHY_SLEEP;

        uint32_t params = USB_DCCPARAMS;
        ramlog_printf("usb: core %lx, %lx", (unsigned long)USB_ID,
                      (unsigned long)params);
        if (!(params & DCC_DEVICE) ||
            (params & DCC_ENDPOINTS) < USB_NUM_ENDPOINTS)
            why = "not the expected core";
    }
    if (why)
        usb_phy_core_off();
    return why;
}

#endif /* !BOOTLOADER or the menu */
#endif /* YPR0N_USB_HW */
