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
#include "backlight.h"
#include "backlight-target.h"
#include "lcd.h"
#include "ascodec-target.h"
#include "blackbox-ypr0n.h"

/* Values as in backlight-ypr0.c: sub-register 1 switches, 3 is the current */
#define BACKLIGHT_REG   0x1b

static bool is_on;

bool backlight_hw_init(void)
{
    backlight_hw_brightness(DEFAULT_BRIGHTNESS_SETTING);
    backlight_hw_on();
    return true;
}

void backlight_hw_on(void)
{
    if (is_on)
        return;
    box_text("light on");
#ifdef HAVE_LCD_ENABLE
    lcd_enable(true);
#endif
    is_on = pmu_write(BACKLIGHT_REG, 1, 0xb1) == 0;
}

void backlight_hw_off(void)
{
    box_text("lightoff");
    pmu_write(BACKLIGHT_REG, 1, 0x00);
    is_on = false;
#ifdef HAVE_LCD_ENABLE
    lcd_enable(false);
#endif
}

void backlight_hw_dark(bool dark)
{
    pmu_write(BACKLIGHT_REG, 1, dark ? 0x00 : 0xb1);
}

void backlight_hw_brightness(int brightness)
{
    brightness = MIN(MAX(brightness, MIN_BRIGHTNESS_SETTING),
                     MAX_BRIGHTNESS_SETTING);
    pmu_write(BACKLIGHT_REG, 3, brightness << 3);
}
