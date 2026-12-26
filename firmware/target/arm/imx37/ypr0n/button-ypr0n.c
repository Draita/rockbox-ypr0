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
#include "button.h"
#include "gpio-imx37.h"
#include "imx37.h"
#include "loader-info.h"

/* Pins as in gpio-ypr.h. Linux has set up the pads. */
static const struct { uint8_t port, pin; uint16_t button; } keys[] =
{   /* pressed = low */
    { 3,  9, BUTTON_UP },
    { 3,  8, BUTTON_DOWN },
    { 3,  5, BUTTON_SELECT },
    { 2, 28, BUTTON_LEFT },
    { 3,  7, BUTTON_RIGHT },
    { 2, 29, BUTTON_BACK },
    { 2, 30, BUTTON_USER },
    { 2, 31, BUTTON_MENU },
};

void button_init_device(void)
{
#ifdef YPR0N_MENU
    /* What a player had in them under Linux. r0Btn.ko (init_module) writes
     * 0x1f0 to all eight, but the first four were read back like this; why is
     * not known. When Linux ran before, all stays as it is. */
    static const struct { uint32_t pad; int ctl; } pads[] =
    {
        { PAD_CSPI2_SCLK, 0x170 }, { PAD_CSPI2_SS1, 0x080 },
        { PAD_CSPI2_MOSI, 0x070 }, { PAD_CSPI2_SS0, 0x040 },
        { PAD_UART1_DTR,  0x1f0 }, { PAD_UART1_DSR, 0x1f0 },
        { PAD_UART1_RI,   0x1f0 }, { PAD_UART1_DCD, 0x1f0 },
    };
    if (loader_info_get())
        return;
    for (unsigned int i = 0; i < ARRAYLEN(pads); i++)
        iomux_set(pads[i].pad, IOMUX_ALT4, pads[i].ctl);
    for (unsigned int i = 0; i < ARRAYLEN(keys); i++)
        gpio_dir(keys[i].port, keys[i].pin, false);
#endif
}

int button_read_device(void)
{
    int buttons = BUTTON_NONE;

    for (unsigned int i = 0; i < ARRAYLEN(keys); i++)
        if (!gpio_read(keys[i].port, keys[i].pin))
            buttons |= keys[i].button;

    if (gpio_read(2, 16)) /* this one is high */
        buttons |= BUTTON_POWER;

    return buttons;
}

bool headphones_inserted(void)
{
    return !gpio_read(1, 5);
}
