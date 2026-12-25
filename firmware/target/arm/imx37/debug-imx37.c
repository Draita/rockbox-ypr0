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
#include <stdbool.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "button.h"
#include "lcd.h"
#include "font.h"
#include "adc.h"
#include "imx37.h"
#include "ccm-imx37.h"
#include "ascodec-target.h"

bool dbg_hw_info(void)
{
    lcd_setfont(FONT_SYSFIXED);

    while (1)
    {
        int line = 0;
        lcd_clear_display();
        lcd_puts(0, line++, "[Clocks, kHz]");
        for (int i = 1; i <= 3; i++)
            lcd_putsf(0, line++, "PLL%d    %u", i, ccm_get_pll(i) / 1000);
        lcd_putsf(0, line++, "CPU     %u", ccm_get_arm() / 1000);
        lcd_putsf(0, line++, "AHB     %u", ccm_get_ahb() / 1000);
        lcd_putsf(0, line++, "IPG     %u", ccm_get_ipg() / 1000);
        lcd_putsf(0, line++, "perclk  %u", ccm_get_perclk() / 1000);
        line++;
        for (int i = 0; i < 6; i++)
            lcd_putsf(0, line++, "CCGR%d   %08lx", i, (unsigned long)
                      REG32(CCM_BASE_ADDR + 0x88 + 4 * i));
        line++;
        lcd_putsf(0, line++, "L2      %s",
                  REG32(L2CC_BASE_ADDR + L2_CACHE_CTL_REG) & 1 ? "on" : "off");
        lcd_putsf(0, line++, "Watchdog %04x",
                  (unsigned int)REG16(WDOG1_BASE_ADDR));
        lcd_putsf(0, line++, "Refused PMU writes: %u", pmu_refused);
        lcd_update();

        if (button_get_w_tmo(HZ/5) == (BUTTON_BACK | BUTTON_REL))
            break;
    }

    lcd_setfont(FONT_UI);
    return false;
}

bool dbg_ports(void)
{
    lcd_setfont(FONT_SYSFIXED);

    while (1)
    {
        int line = 0;
        lcd_clear_display();
        for (int i = 0; i < 3; i++)
        {
            unsigned int base = GPIO1_BASE_ADDR + i * 0x4000;
            lcd_putsf(0, line++, "GPIO%d pins %08lx", i + 1,
                      (unsigned long)REG32(base + 8));
            lcd_putsf(0, line++, "      out  %08lx",
                      (unsigned long)REG32(base + 4));
        }
        line++;
        lcd_putsf(0, line++, "Battery %d mV",
                  adc_read(ADC_BATTERY) * ADC_BATTERY_MV);
        lcd_puts(0, line++, "Power chip:");
        for (int i = 0; i < 0x40; i++)
            if (i != 0x1c && (i < 0x17 || i > 0x1b)) /* those have subs */
                lcd_putsxyf(i % 8 * 24, (line + i / 8) * SYSFONT_HEIGHT,
                            "%02x", pmu_read(i, 0) & 0xff);
        lcd_update();

        if (button_get_w_tmo(HZ/2) == (BUTTON_BACK | BUTTON_REL))
            break;
    }

    lcd_setfont(FONT_UI);
    return false;
}
