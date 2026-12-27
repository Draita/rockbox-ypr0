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
#include "lcd.h"
#include "lcd-target.h"
#include "imx37.h"
#include "blackbox-ypr0n.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"

/* The panel's controller on CSPI3, with 9 bit words: bit 8 is 0 for a command
 * and 1 for its data. All commands, values and pauses are those of Samsung's
 * kernel (lcd_poweron c01038c8, lcd_poweroff c01037a4) and MBoot (0x11168).
 * Neither switches a supply for the panel, so neither do we. */

#define CSPI3_RXDATA    REG32(CSPI3_BASE_ADDR + 0x00)
#define CSPI3_TXDATA    REG32(CSPI3_BASE_ADDR + 0x04)
#define CSPI3_CTRL      REG32(CSPI3_BASE_ADDR + 0x08)
#define CSPI3_CONFIG    REG32(CSPI3_BASE_ADDR + 0x0c)
#define CSPI3_INT       REG32(CSPI3_BASE_ADDR + 0x10)

/* 9 bits, chip select 1, channel 1 is master, enabled (MBoot 0x119a8) */
#define CTRL_BASE       0x00840021
#define CTRL_XCH        (1 << 2)
#define CTRL_PRE_DIV(n) (((n) - 1) << 12)
#define CTRL_POST_DIV(n) ((n) << 8)         /* by 2 to the power n */
#define CONFIG_PANEL    0x00220222 /* MBoot and Linux: mode 3, CS per word */
#define FIFO_WORDS      64

#define CCM_CSCMR1      REG32(CCM_BASE_ADDR + 0x34)
#define CCM_CSCDR2      REG32(CCM_BASE_ADDR + 0x60)

#define SPI_MAX_HZ      7000000 /* what MBoot asks for */

#define DATA            0x100

static int fifo_fill;
static bool spi_ok;

static unsigned int spi_input_clock(void)
{
    unsigned int source = (CCM_CSCMR1 >> 4) & 3;
    unsigned int div = CCM_CSCDR2;
    unsigned int rate = source == 3 ? 24000000 : ccm_get_pll(source + 1);

    return rate / (((div >> 25) & 7) + 1) / (((div >> 19) & 0x3f) + 1);
}

static void spi_open(void)
{
    ccm_gate(CG_CSPI3_IPG, true);
    ccm_gate(CG_CSPI3, true);

    iomux_set(PAD_SD2_CMD, IOMUX_ALT2, IOMUX_KEEP);
    iomux_set(PAD_SD2_CLK, IOMUX_ALT2, IOMUX_KEEP);
    iomux_set(PAD_SD2_DATA0, IOMUX_ALT2, IOMUX_KEEP);
    iomux_set(PAD_SD2_DATA3, IOMUX_ALT2, IOMUX_KEEP);

    unsigned int div = (spi_input_clock() + SPI_MAX_HZ - 1) / SPI_MAX_HZ;
    int post = 0;
    for (; div > 16; div = (div + 1) / 2)
        post++;

    CSPI3_CTRL = 0; /* empties the FIFOs */
    CSPI3_CTRL = CTRL_BASE | CTRL_PRE_DIV(div) | CTRL_POST_DIV(post);
    CSPI3_INT = 0;
    CSPI3_CONFIG = CONFIG_PANEL;
    fifo_fill = 0;
    spi_ok = true;
}

static void spi_flush(void)
{
    if (fifo_fill == 0)
        return;

    CSPI3_CTRL |= CTRL_XCH;
    /* 64 words take 0.1 ms */
    for (int limit = 10000; CSPI3_CTRL & CTRL_XCH; limit--)
    {
        if (limit == 0)
        {
            /* Nothing more is sent until the next spi_open() */
            CSPI3_CTRL = 0;
            spi_ok = false;
            fifo_fill = 0;
            return;
        }
        udelay(1);
    }

    for (; fifo_fill > 0; fifo_fill--)
        (void)CSPI3_RXDATA;
}

static inline void spi_put(unsigned int word)
{
    if (!spi_ok)
        return;

    CSPI3_TXDATA = word;
    if (++fifo_fill == FIFO_WORDS)
        spi_flush();
}

static bool spi_close(void)
{
    spi_flush();
    ccm_gate(CG_CSPI3, false);
    ccm_gate(CG_CSPI3_IPG, false);
    return spi_ok;
}

/* Lists of: number of bytes, command, its data. A 0 for the number means a
 * pause of that many ms follows. PANEL_END closes the list. */
#define PANEL_END   0xff

static const uint8_t panel_init_1[] =
{
    1, 0x11,                            /* sleep out */
    0, 120,
    3, 0xf0, 0x5a, 0x5a,                /* unlock the settings */
    1, 0x35,
    2, 0x36, 0x48,
    2, 0x3a, 0x66,                      /* 18 bits per pixel */
    2, 0x51, 0xd9,
    2, 0x53, 0x2c,
    2, 0x55, 0x00,
    2, 0x5e, 0x03,
    4, 0xc0, 0x80, 0x80, 0x20,
    2, 0xc1, 0x03,
    3, 0xc3, 0x7f, 0x3d,
    2, 0x55, 0x03,
    0, 10,
    13, 0xf2, 0x28, 0x60, 0x7f, 0x05, 0x05, 0x00, 0x00, 0x15, 0x48, 0x00,
        0x07, 0x01,
    PANEL_END
};

/* The only difference between Linux and MBoot */
static const uint8_t panel_from_rgb[] =
{
    5, 0xf7, 0x00, 0x01, 0x00, 0x80,
    PANEL_END
};
static const uint8_t panel_from_memory[] =
{
    5, 0xf7, 0x00, 0x00, 0x00, 0x80,
    PANEL_END
};

#define GAMMA \
    17, 0xfa, 0x0a, 0x08, 0x25, 0x24, 0x23, 0x24, 0x17, 0x3e, 0x35, 0x1f, \
        0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, \
    17, 0xfb, 0x00, 0x00, 0x25, 0x24, 0x23, 0x24, 0x17, 0x3e, 0x35, 0x1f, \
        0x0a, 0x00, 0x00, 0x00, 0x00, 0x00

static const uint8_t panel_init_2[] =
{
    7, 0xf5, 0x00, 0x47, 0x67, 0x00, 0x00, 0x00,
    10, 0xf6, 0x01, 0x00, 0x07, 0x00, 0x01, 0x0c, 0x03, 0x0c, 0x03,
    12, 0xf4, 0x09, 0x00, 0x00, 0x00, 0x22, 0x67, 0x04, 0x02, 0x2a, 0x62,
        0x03,
    2, 0xf9, 0x04, GAMMA,               /* one table per colour */
    2, 0xf9, 0x02, GAMMA,
    2, 0xf9, 0x01, GAMMA,
    3, 0xf0, 0xa5, 0xa5,                /* lock */
    PANEL_END
};

static const uint8_t panel_on[] =
{
    1, 0x29,
    0, 40,
    PANEL_END
};

static const uint8_t panel_sleep[] =
{
    1, 0x28,                            /* display off */
    0, 40,
    5, 0xf7, 0x00, 0x00, 0x00, 0x80,
    0, 40,
    1, 0x10,                            /* sleep in */
    0, 120,
    PANEL_END
};

static void panel_wait(int ms)
{
    /* The first tick may come at once */
    if (ms < 1000 / HZ)
        udelay(ms * 1000);
    else
        sleep(ms * HZ / 1000 + 1);
}

static void panel_send(const uint8_t *list)
{
    while (*list != PANEL_END)
    {
        int count = *list++;

        if (count == 0)
        {
            spi_flush();
            panel_wait(*list++);
            continue;
        }

        spi_put(*list++);
        while (--count > 0)
            spi_put(DATA | *list++);
        /* MBoot and Linux send each command on its own */
        spi_flush();
    }
}

bool panel_setup(bool rgb)
{
    /* Reset is GPIO3_12, low for 1 ms (MBoot 0x118e4, kernel c0026ba0) */
    box_text("lcd: panel reset");
    panel_wait(50);
    iomux_set(PAD_DI1_PIN13, IOMUX_ALT4, IOMUX_KEEP);
    gpio_dir(3, 12, true);
    gpio_write(3, 12, false);
    panel_wait(1);
    gpio_write(3, 12, true);
    panel_wait(10);

    box_text("lcd: panel setup");
    spi_open();
    panel_send(panel_init_1);
    panel_send(rgb ? panel_from_rgb : panel_from_memory);
    panel_send(panel_init_2);
    return spi_close();
}

bool panel_display_on(void)
{
    box_text("lcd: panel on");
    spi_open();
    panel_send(panel_on);
    return spi_close();
}

bool panel_off(void)
{
    spi_open();
    panel_send(panel_sleep);
    return spi_close();
}

static void panel_range(int command, int first, int last)
{
    spi_put(command);
    spi_put(DATA | first >> 8);
    spi_put(DATA | (first & 0xff));
    spi_put(DATA | last >> 8);
    spi_put(DATA | (last & 0xff));
    spi_flush();
}

bool panel_write_rect(const uint8_t *src, int stride,
                      int x, int y, int width, int height)
{
    spi_open();
    panel_range(0x2a, x, x + width - 1);
    panel_range(0x2b, y, y + height - 1);
    spi_put(0x2c);

    for (; height > 0 && spi_ok; height--, src += stride)
    {
        const uint8_t *p = src;

        /* Red first here (MBoot 0x110f8), blue first in memory */
        for (int i = width; i > 0; i--, p += 3)
        {
            spi_put(DATA | p[2]);
            spi_put(DATA | p[1]);
            spi_put(DATA | p[0]);
        }
    }

    return spi_close();
}
