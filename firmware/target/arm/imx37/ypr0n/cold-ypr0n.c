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
#include "ascodec-target.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"
#include "sleep-imx37.h"
#include "cold-ypr0n.h"
#include "ramlog.h"

#define CCM_CSCMR1      REG32(CCM_BASE_ADDR + 0x34)
#define CSCMR1_PER_IPG  (1 << 18)
#define CSCMR1_PER_24M  (1 << 2)

/* PERCLK (timer, I2C) from the 24 MHz crystal instead of the 66.5 MHz bus
 * clock, as the kernel does before it starts its timer. The divider in CBCDR2
 * is the same after MBoot: 8 MHz. The timer needs whole MHz. */
void cold_clocks(void)
{
    uint32_t sel = CCM_CSCMR1;

    if ((sel & (CSCMR1_PER_IPG | CSCMR1_PER_24M)) != CSCMR1_PER_24M)
        CCM_CSCMR1 = (sel & ~CSCMR1_PER_IPG) | CSCMR1_PER_24M;
}

/* The buttons as GPIO, for the menu and Rockbox. 0x1f0 is what r0Btn.ko writes
 * to all eight: a pull-up of 22k. Four of them read back as something else
 * under Linux. Always written: on a player the pads are GPIO already after
 * MBoot, but without a pull-up (pad control 1), and then a button that was
 * pressed once stays low. */
#define KEY_PAD_CTL     (PAD_CTL_HYS_ENABLE | PAD_CTL_PKE_ENABLE | \
                         PAD_CTL_PUE_PULL | PAD_CTL_22K_PU)
static const struct { uint8_t port, pin; uint32_t pad; } keys[] =
{
    { 3,  5, PAD_CSPI2_MOSI }, { 3,  7, PAD_CSPI2_SS0 },
    { 3,  8, PAD_CSPI2_SS1  }, { 3,  9, PAD_CSPI2_SCLK },
    { 2, 28, PAD_UART1_DTR  }, { 2, 29, PAD_UART1_DSR },
    { 2, 30, PAD_UART1_RI   }, { 2, 31, PAD_UART1_DCD },
};

#define MUX(pad)        REG32(IOMUXC_BASE_ADDR + ((pad) >> 16))
#define CTL(pad)        REG32(IOMUXC_BASE_ADDR + ((pad) & 0xffff))
#define MUX_MODE        7
/* Pad settings for a group of pads that has no mux register */
#define IOMUXC_GROUP_H3 REG32(IOMUXC_BASE_ADDR + 0x4d0)
#define GPIO1_GDIR      REG32(GPIO1_BASE_ADDR + 0x04)

void cold_board(void)
{
    int pads = 0;

    for (unsigned int i = 0; i < ARRAYLEN(keys); i++)
    {
        if ((MUX(keys[i].pad) & MUX_MODE) != IOMUX_ALT4 ||
            CTL(keys[i].pad) != KEY_PAD_CTL)
            pads++;
        gpio_dir(keys[i].port, keys[i].pin, false);
        iomux_set(keys[i].pad, IOMUX_ALT4, KEY_PAD_CTL);
    }

    /* The headphone detection. MBoot drives this pin high. */
    if (GPIO1_GDIR & (1 << 5))
    {
        gpio_dir(1, 5, false);
        CTL(PAD_GPIO1_5) = 0x100;
        pads++;
    }

    /* Two the kernel sets with the panel's SPI and the radio's I2C. The first
     * can't tell whether that was done: a player shows a0 for the kernel's e0. */
    if (IOMUXC_GROUP_H3 != 0x100)
    {
        CTL(PAD_SD2_CMD) = 0xe0;
        IOMUXC_GROUP_H3 = 0x100;
        pads += 2;
    }

    int clock = srtc_start();
    if (pads || clock)
        ramlog_printf("cold: %d pads set, clock %s", pads, clock > 0 ?
                      "started" : clock ? "DOES NOT RUN" : "ran");
}

#ifdef YPR0N_MENU
/* What Rockbox reads or relies on without setting it, with the value MBoot
 * leaves (seen while MBoot's own code ran in the emulator). Only blocks that
 * always have a clock and are mapped. */
static const struct { uint32_t addr, mboot; } regs[] =
{
    { PLL1_BASE_ADDR, 0x1232 },         /* 532 MHz, not touched */
    { PLL2_BASE_ADDR, 0x1232 },         /* 665 MHz: IPU, SPI, card */
    { PLL3_BASE_ADDR, 0x0232 },         /* 216 MHz */
    { CCM_BASE_ADDR + 0x04, 0x00000001 },
    { CCM_BASE_ADDR + 0x0c, 0x00000100 },
    { CCM_BASE_ADDR + 0x18, 0x00001180 },
    { CCM_BASE_ADDR + 0x1c, 0x00000004 },   /* the IPU's clock */
    { CCM_BASE_ADDR + 0x20, 0x00000000 },
    { CCM_BASE_ADDR + 0x24, 0x00000000 },
    { CCM_BASE_ADDR + 0x2c, 0x0000001c },
    { CCM_BASE_ADDR + 0x30, 0x00001c00 },   /* the IPU's clock */
    { CCM_BASE_ADDR + 0x34, 0xa5a6a020 },
    { CCM_BASE_ADDR + 0x38, 0x00000000 },
    { CCM_BASE_ADDR + 0x3c, 0x01450b21 },   /* the card's clock */
    { CCM_BASE_ADDR + 0x44, 0x00860041 },
    { CCM_BASE_ADDR + 0x60, 0x02080000 },   /* the SPI clock */
    { CCM_BASE_ADDR + 0x74, 0x00000079 },
    { CCM_BASE_ADDR + 0x88, 0xffffffff },   /* gates: all open */
    { CCM_BASE_ADDR + 0x8c, 0xffffffff },
    { CCM_BASE_ADDR + 0x90, 0xffffffff },
    { CCM_BASE_ADDR + 0x94, 0xffffffff },
    { CCM_BASE_ADDR + 0x98, 0xffffffff },
    { CCM_BASE_ADDR + 0x9c, 0xffffffff },
    { ARM1176_BASE_ADDR + 0x14, 0x00000000 },
    { ARM1176_BASE_ADDR + 0x18, 0x00077713 },
    { GPIO1_BASE_ADDR + 0x04, 0x800002a3 },
    { GPIO2_BASE_ADDR + 0x04, 0x00003000 },
    { GPIO3_BASE_ADDR + 0x04, 0x00001000 },
    { IOMUXC_BASE_ADDR + 0x0fc, 3 },        /* external power */
    { IOMUXC_BASE_ADDR + 0x114, 4 },        /* Power */
    { IOMUXC_BASE_ADDR + 0x17c, 0 },        /* GPIO1_31, not used */
    { IOMUXC_BASE_ADDR + 0x18c, 4 },        /* panel reset */
    { IOMUXC_BASE_ADDR + 0x22c, 1 },
};

/* The power chip: supplies and the like. Only read. */
static const struct { uint8_t reg, sub, mboot; } chip[] =
{
    { 0x17, 1, 0xb0 }, { 0x17, 2, 0xd0 }, { 0x17, 7, 0xc0 },
    { 0x18, 1, 0x78 }, { 0x18, 2, 0x7d }, { 0x18, 6, 0x00 },
    { 0x18, 7, 0x00 }, { 0x19, 1, 0x5c }, { 0x19, 2, 0x00 },
    { 0x1a, 1, 0x00 }, { 0x1a, 2, 0x00 }, { 0x1a, 5, 0x00 },
    { 0x1a, 7, 0x00 }, { 0x1b, 2, 0x00 }, { 0x21, 0, 0x00 },
};

void cold_log(void)
{
    ramlog_puts("cold: address, now, after MBoot");
    for (unsigned int i = 0; i < ARRAYLEN(regs); i++)
    {
        uint32_t now = REG32(regs[i].addr);
        if (now != regs[i].mboot)
            ramlog_printf(" %lx %lx %lx", (unsigned long)regs[i].addr,
                          (unsigned long)now, (unsigned long)regs[i].mboot);
    }
    for (unsigned int i = 0; i < ARRAYLEN(chip); i++)
    {
        int now = pmu_read(chip[i].reg, chip[i].sub);
        if (now != chip[i].mboot)
            ramlog_printf(" chip %02x.%d %02x %02x", chip[i].reg, chip[i].sub,
                          now, chip[i].mboot);
    }
}

/* Not here: the headphone pin, because it would have to be driven against
 * whatever is plugged in; the codec's supply, which is never written back; clocks,
 * because MBoot's sources may be off. */
void cold_put_back(void)
{
    /* The codec's clock. MBoot's own values are not on the list of what may be
     * written; this is how the kernel switches it off (0xc0181b50). */
    pmu_write(0x1a, 5, 0x0c);

    srtc_stop();

    for (unsigned int i = 0; i < ARRAYLEN(keys); i++)
        iomux_set(keys[i].pad, IOMUX_ALT0, IOMUX_KEEP);

    ramlog_puts("cold: buttons, clock, codec clock, timer clock as after MBoot");

    /* Last: the timer and I2C run on it */
    disable_interrupt(IRQ_FIQ_STATUS);
    CCM_CSCMR1 = (CCM_CSCMR1 & ~CSCMR1_PER_24M) | CSCMR1_PER_IPG;
}
#endif /* YPR0N_MENU */
