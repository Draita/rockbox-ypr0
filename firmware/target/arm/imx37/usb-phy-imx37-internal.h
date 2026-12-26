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

#ifndef USB_PHY_IMX37_INTERNAL_H
#define USB_PHY_IMX37_INTERNAL_H

#include "imx37.h"
#include "ccm-imx37.h"

#define PLL3_CTL        REG32(PLL3_BASE_ADDR)
#define PLL_ON          (1 << 5)
#define PLL_LOCKED      (1 << 0)
#define CCM_CSCMR1      REG32(CCM_BASE_ADDR + 0x34)
#define PHY_FROM_PLL3   (1 << 26)   /* 0: from the 24 MHz crystal */
#define CCM_CDCDR       REG32(CCM_BASE_ADDR + 0x54)
#define CCM_CCGR0       REG32(CCM_BASE_ADDR + 0x88)
#define CCM_CCGR1       REG32(CCM_BASE_ADDR + 0x8c)
#define CCM_CCGR2       REG32(CCM_BASE_ADDR + 0x90)
#define GATE_BITS(cg)   (3u << (cg) % 16 * 2)

#define USB_REG(o)      REG32(OTG_BASE_ADDR + (o))
#define USB_ID          USB_REG(0x000)
#define USB_DCCPARAMS   USB_REG(0x124)
#define DCC_DEVICE      (1 << 7)
#define DCC_ENDPOINTS   0x1f

#define USB_CMD         USB_REG(0x140)
#define CMD_RUN         (1 << 0)
#define CMD_RESET       (1 << 1)
#define USB_INTR        USB_REG(0x148)
#define USB_STS         USB_REG(0x144)
#define STS_RESET       (1 << 6)
#define USB_PORTSC      USB_REG(0x184)
#define PORTSC_PHY_SLEEP (1 << 23)

/* CG_USB is only needed at the start. After that the core has its clock from
 * the PHY. */
static const uint8_t gates[] = { CG_USB, CG_USB_PHY, CG_TMAX1, CG_USB_AHB };

/* The clocks, see usb-phy-imx37.c. NULL, or why not. */
bool usb_phy_pll3_run(bool on);
const char *usb_phy_clocks_on(void);

#endif /* USB_PHY_IMX37_INTERNAL_H */
