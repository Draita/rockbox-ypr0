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
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "lcd.h"
#include "lcd-target.h"
#include "loader-info.h"
#include "ramlog.h"
#ifdef BOOTLOADER
#include "button.h"
#include "console-ypr0n.h"
#include "ccm-imx37.h"
#include "../../../../../bootloader/ypr0n-stages.h"
#endif

/* The screen without Linux. Three ways, best one first:
 * C: Linux's IPU setup keeps running, only our frame is put in it
 * B: our own IPU setup, the same register values
 * A: pixels over SPI, slow, but needs nothing of the IPU
 * After the screen was switched off, C comes back as B: the IPU was stopped. */

static enum lcd_path path = LCD_PATH_NONE;

enum lcd_path lcd_get_path(void)
{
    return path;
}

static bool start_ipu(void)
{
    if (ipu_start(FRAME) && panel_setup(true) && panel_display_on())
    {
        path = LCD_PATH_IPU;
        return true;
    }
    ipu_stop();
    return false;
}

static bool start_spi(void)
{
    /* The panel's memory holds anything after a reset, so fill it before the
     * display goes on, as MBoot does */
    if (panel_setup(false) &&
        panel_write_rect((uint8_t *)FRAME, FRAME_STRIDE, 0, 0,
                         LCD_WIDTH, LCD_HEIGHT) &&
        panel_display_on())
    {
        path = LCD_PATH_SPI;
        return true;
    }
    return false;
}

static bool start_linux(void)
{
    const struct loader_info *info = loader_info_get();

    if (info && (info->flags & LOADER_FLAG_FB) && ipu_take_over(FRAME, 0))
    {
        path = LCD_PATH_LINUX;
        return true;
    }
    return false;
}

void lcd_init_device(void)
{
    /* In the test program the screen may be in use already */
    if (path != LCD_PATH_NONE)
        return;

    memset((void *)FRAME, 0, FRAME_BYTES);
    lcd_set_active(start_linux() || start_ipu() || start_spi());
    ramlog_printf("lcd: path %d", path);
}

void lcd_enable(bool enable)
{
    /* Before the start of this driver the screen isn't ours: the backlight
     * calls this in every stage of the test program, which show their text in
     * the picture that Linux left */
    if (path == LCD_PATH_NONE || lcd_active() == enable)
        return;

    if (enable)
    {
        if (!start_ipu() && !start_spi())
        {
            ramlog_puts("lcd: can't switch on");
            return;
        }
        lcd_set_active(true);
        send_event(LCD_EVENT_ACTIVATION, NULL);
    }
    else
    {
        /* First, so that nobody draws over SPI in between */
        lcd_set_active(false);
        panel_off();
        ipu_stop();
    }
}

void lcd_update_rect(int x, int y, int width, int height)
{
    if (!lcd_active())
        return;

    if (x + width > LCD_WIDTH)
        width = LCD_WIDTH - x;
    if (x < 0)
        width += x, x = 0;
    if (y + height > LCD_HEIGHT)
        height = LCD_HEIGHT - y;
    if (y < 0)
        height += y, y = 0;
    if (width <= 0 || height <= 0)
        return;

    for (int row = y; row < y + height; row++)
        memcpy(LCD_FRAMEBUF_ADDR(x, row), FBADDR(x, row),
               width * sizeof (fb_data));

    if (path == LCD_PATH_SPI)
        panel_write_rect((uint8_t *)LCD_FRAMEBUF_ADDR(x, y), FRAME_STRIDE,
                         x, y, width, height);
}

void lcd_update(void)
{
    lcd_update_rect(0, 0, LCD_WIDTH, LCD_HEIGHT);
}

#ifdef BOOTLOADER
/** Stage 2 of the test program **/

/* Eight colour bars in a black border, with a white line of 1 pixel along the
 * very edge: a missing side means that the picture is shifted */
static void draw_test_picture(void)
{
    static const uint8_t bars[8][3] = /* blue, green, red */
    {
        { 255, 255, 255 }, { 0, 255, 255 }, { 255, 255, 0 }, { 0, 255, 0 },
        { 255, 0, 255 }, { 0, 0, 255 }, { 255, 0, 0 }, { 64, 64, 64 },
    };
    uint8_t *p = (uint8_t *)FRAME;

    for (int y = 0; y < LCD_HEIGHT; y++)
    {
        for (int x = 0; x < LCD_WIDTH; x++, p += 3)
        {
            bool edge = x == 0 || y == 0 || x == LCD_WIDTH - 1 ||
                        y == LCD_HEIGHT - 1;
            bool bar = x >= 8 && x < LCD_WIDTH - 8 && y >= 160 && y < 304;

            for (int c = 0; c < 3; c++)
                p[c] = edge ? 255 : bar ? bars[(x - 8) / 28][c] : 0;
        }
    }
}

static void draw_text(const char *name)
{
    con_init((void *)FRAME, FRAME_STRIDE, 24);
    draw_test_picture();
    con_status(3, " Screen test %s", name);
    con_status(5, " White line on all four sides?");
    con_status(6, " Bars from the left: white, yellow,");
    con_status(7, " light blue, green, pink, red,");
    con_status(8, " blue, grey");
    con_status(10, " All right: press the middle button.");
    con_status(11, " Not right: Power, or wait 10 s.");
    /* The text's background may have covered the line */
    for (int y = 0; y < LCD_HEIGHT; y++)
    {
        memset((uint8_t *)FRAME + y * FRAME_STRIDE, 255, 3);
        memset((uint8_t *)FRAME + (y + 1) * FRAME_STRIDE - 3, 255, 3);
    }
}

/* Returns whether somebody confirmed the picture */
static bool ask(const char *name)
{
    int button = stage_wait_button(10 * HZ);
    bool good = button != BUTTON_NONE && !(button & BUTTON_POWER);

    ramlog_printf("screen %s: started, %s", name,
                  good ? "confirmed with a key" :
                  button ? "rejected with Power" : "nobody confirmed");
    return good;
}

static void log_ipu(void)
{
    uint32_t errors;
    int frames = ipu_count_frames(500, &errors);

    ramlog_printf("ipu: divider %d, %d pictures in 0.5 s (about 45), "
                  "errors %08lx", ipu_divider(), frames,
                  (unsigned long)errors);
}

int stage_screen(void)
{
    static const char linux_name[] = "C, Linux's setup";
    static const char spi_name[] = "A, SPI";
    static const char ipu_name[] = "B, own IPU setup";
    int passed = 0, wanted = 3;

    ramlog_printf("ccm: CBCDR2-6 %08lx %08lx %08lx %08lx %08lx CAMR %08lx "
                  "CDCR %08lx",
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x18),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x1c),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x20),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x24),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x28),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x30),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x6c));

    /* C goes first: it needs what Linux left, and that is gone after B. It
     * is also the only one that sends nothing to the panel. */
    draw_text(linux_name);
    if (start_linux())
    {
        log_ipu();
        passed += ask(linux_name);
    }
    else
    {
        /* Nothing wrong: Rockbox then uses B */
        ramlog_printf("screen %s: not possible, skipped", linux_name);
        wanted--;
    }

    draw_text(spi_name);
    if (start_spi())
        passed += ask(spi_name);
    else
        ramlog_printf("screen %s: SPI timed out", spi_name);

    draw_text(ipu_name);
    bool ipu = start_ipu();
    if (ipu)
    {
        log_ipu();
        passed += ask(ipu_name);
    }
    else
        ramlog_printf("screen %s: failed", ipu_name);

    /* What follows goes to the console, which needs a picture that is sent
     * all the time. If B didn't work there is only this last one over SPI. */
    con_init((void *)FRAME, FRAME_STRIDE, 24);
    con_clear();
    con_printf("Screen: %d of %d confirmed\n", passed, wanted);
    if (!ipu)
    {
        con_printf("B failed, this picture stays.\nPower = restart\n");
        start_spi();
    }
    lcd_set_active(true);
    return passed == wanted ? 0 : -1;
}
#endif /* BOOTLOADER */
