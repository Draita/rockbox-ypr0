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
#include "backlight-target.h"
#include "lcd-target.h"
#include "loader-info.h"
#include "ramlog.h"
#include "blackbox-ypr0n.h"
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
    box_text("lcd: ipu start");
    if (ipu_start(FRAME) && panel_setup(true) && panel_display_on())
    {
        path = LCD_PATH_IPU;
        box_text("lcd: on");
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
    bool on = start_linux();
    if (!on)
    {
        /* A panel in reset is white. The kernel switches the light off for
         * that too, MBoot has left it on. */
        backlight_hw_dark(true);
        on = start_ipu() || start_spi();
        sleep(HZ/25);           /* the first black picture */
        backlight_hw_dark(false);
    }
    lcd_set_active(on);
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
        box_text("lcd: panel off");
        panel_off();
        box_text("lcd: ipu stop");
        ipu_stop();
        box_text("lcd: off");
    }
}

void *lcd_get_scanout(void)
{
    /* Over SPI the panel has to be sent the pixels, see lcd_update_rect() */
    return lcd_active() && path != LCD_PATH_SPI ? (void *)FRAME : NULL;
}

volatile struct lcd_drawn lcd_drawn;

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

    unsigned long start = usec_timer();
    lcd_drawn.now = true;

    for (int row = y; row < y + height; row++)
        memcpy(LCD_FRAMEBUF_ADDR(x, row), FBADDR(x, row),
               width * sizeof (fb_data));

    if (path == LCD_PATH_SPI)
        panel_write_rect((uint8_t *)LCD_FRAMEBUF_ADDR(x, y), FRAME_STRIDE,
                         x, y, width, height);

    unsigned long end = usec_timer();
    lcd_drawn.now = false;
    lcd_drawn.end = end;
    lcd_drawn.count++;
    lcd_drawn.longest = MAX(lcd_drawn.longest, end - start);
}

void lcd_update(void)
{
    lcd_update_rect(0, 0, LCD_WIDTH, LCD_HEIGHT);
}

#ifdef BOOTLOADER
/** Stage 2 of the test program **/

/* The questions are asked in the picture that Linux left, for as long as that
 * runs: it is known to be readable. Only the last test stops it. */

static void *linux_text;        /* that picture, NULL = there is none */
static uint32_t linux_frame;    /* the same as a physical address */

/* Top left a large number, 1 pixel of white along the very edge, and below:
 * - bars: other colours = order of the bytes
 * - ramps from dark to bright: steps or jumps = bits on the wrong pins
 * - lines and dots of 1 pixel: coloured or moving = pixel clock */
static void draw_test_picture(int number, const char *name)
{
    static const uint8_t bars[8][3] = /* blue, green, red */
    {
        { 255, 255, 255 }, { 0, 255, 255 }, { 255, 255, 0 }, { 0, 255, 0 },
        { 255, 0, 255 }, { 0, 0, 255 }, { 255, 0, 0 }, { 64, 64, 64 },
    };
    uint8_t *p = (uint8_t *)FRAME;
    char text[2] = { '0' + number, 0 };

    memset(p, 0, FRAME_BYTES);
    con_init(p, FRAME_STRIDE, 24);
    con_big(12, 12, 8, text);
    con_big(72, 20, 2, "Good? Press");
    con_big(72, 40, 2, "the middle");
    con_big(72, 60, 2, "button");
    con_status(12, "  Test %s", name);
    con_status(14, "  White line on all four sides?");
    con_status(15, "  Bars from the left: white, yellow,");
    con_status(16, "  light blue, green, pink, red,");
    con_status(17, "  blue, grey");
    con_status(18, "  Not good: any other button");

    for (int y = 0; y < LCD_HEIGHT; y++)
    {
        for (int x = 0; x < LCD_WIDTH; x++, p += 3)
        {
            int column = x - 8;

            if (x == 0 || y == 0 || x == LCD_WIDTH - 1 || y == LCD_HEIGHT - 1)
                p[0] = p[1] = p[2] = 255;
            else if (column < 0 || column >= 224 || y < 160 || y >= 304)
                continue;
            else if (y < 224)
                memcpy(p, bars[column / 28], 3);
            else if (y < 272) /* blue, green, red, all three */
            {
                int row = (y - 224) / 12;
                for (int c = 0; c < 3; c++)
                    p[c] = row == c || row == 3 ? column * 255 / 223 : 0;
            }
            else if (y >= 280) /* columns, lines, dots */
                p[0] = p[1] = p[2] = (column < 72 ? x : column < 148 ? y :
                                      x + y) & 1 ? 255 : 0;
        }
    }
}

/* Back to the text in Linux's picture */
static void text_begin(void)
{
    con_init(linux_text, FRAME_STRIDE, 24);
    con_clear();
}

/* Before each test, as long as there is a screen to say it on */
static void announce(int number, const char *what)
{
    if (!linux_text)
        return;
    con_printf("\nNext: picture %d, %s.\n"
               "It has a large %d. Look at it, then:\n"
               "  good = middle button\n"
               "  not good = any other button\n"
               "It goes on by itself after 30 s.\n\n"
               "Press the middle button to see it.\n",
               number, what, number);
    stage_wait_button(60 * HZ);
}

/* Returns whether somebody confirmed the picture */
static bool ask(const char *name)
{
    int button = stage_wait_button(30 * HZ);

    ramlog_printf("screen %s: %s (button %x)", name,
                  button == BUTTON_SELECT ? "confirmed" :
                  button ? "rejected" : "no answer", button);
    return button == BUTTON_SELECT;
}

/* Once more, now that the text is readable again */
static bool ask_again(const char *name)
{
    con_printf("Was picture %s good?\n"
               "  yes = middle button\n"
               "  no, or not seen = any other button\n", name);
    return ask(name);
}

static void log_sent(void)
{
    uint32_t errors;
    int frames = ipu_count_frames(500, &errors);

    ramlog_printf("ipu: divider %d, %d pictures in 0.5 s (about 45), "
                  "errors %08lx", ipu_divider(), frames,
                  (unsigned long)errors);
}

/* C: the IPU as Linux left it, with our frame. Nothing goes to the panel. */
static bool test_linux(void)
{
    static const char name[] = "1 (C, Linux's setup)";

    announce(1, "Linux's own setup");
    draw_test_picture(1, name);
    if (!ipu_take_over(FRAME, linux_frame))
    {
        ramlog_printf("screen %s: not possible", name);
        ipu_log("C failed");
        text_begin();
        con_printf("Picture 1 is not possible, skipped.\n");
        return false;
    }
    ipu_log("C");
    log_sent();
    bool good = ask(name);

    bool back = ipu_take_over(linux_frame, FRAME);
    ramlog_printf("screen: Linux's frame %s", back ? "back" : "NOT back");
    text_begin();
    return good || ask_again(name);
}

/* A: over SPI, while the IPU goes on unseen. The panel is then set up for the
 * IPU again, which shows that the panel's half of B is right. */
static bool test_spi(void)
{
    static const char name[] = "2 (A, SPI)";

    announce(2, "sent over SPI");
    draw_test_picture(2, name);
    bool good = false, sent = start_spi();
    if (sent)
        good = ask(name);
    else
        ramlog_printf("screen %s: SPI timed out", name);

    if (linux_text)
    {
        text_begin();
        bool back = panel_setup(true) && panel_display_on();
        ramlog_printf("screen: panel to the IPU again: %s",
                      back ? "sent" : "SPI timed out");
        con_printf("This is Linux's picture again.\n");
        if (sent && !good)
            good = ask_again(name);
    }
    return good;
}

/* B: everything ourselves, what Rockbox uses. Linux's picture ends here. */
static bool test_ipu(void)
{
    static const char name[] = "3 (B, own IPU setup)";

    announce(3, "our own setup");
    draw_test_picture(3, name);
    if (!start_ipu())
    {
        ramlog_printf("screen %s: failed", name);
        ipu_log("B failed");
        return false;
    }
    ipu_log("B");
    log_sent();
    ramlog_printf("frame: %08lx %08lx, bar %08lx", (unsigned long)REG32(FRAME),
                  (unsigned long)REG32(FRAME + FRAME_STRIDE),
                  (unsigned long)REG32(FRAME + 170 * FRAME_STRIDE + 60));
    return ask(name);
}

int stage_screen(void)
{
    const struct loader_info *info = loader_info_get();

    ramlog_printf("ccm: CBCDR2-6 %08lx %08lx %08lx %08lx %08lx CAMR %08lx "
                  "CDCR %08lx",
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x18),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x1c),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x20),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x24),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x28),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x30),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x6c));
    ipu_log("Linux");

    /* Only the format that our own frame has too */
    if (con_buffer() && info && info->fb_bpp == 24 &&
        info->fb_stride == FRAME_STRIDE && (info->flags & LOADER_FLAG_FB_BGR))
    {
        linux_text = con_buffer();
        linux_frame = info->fb_addr;
        con_printf("Three pictures. In between the screen\n"
                   "can flash or be dark for a second.\n");
    }

    bool linux_good = linux_text && test_linux();
    bool spi_good = test_spi();
    bool ipu_good = test_ipu();

    /* The rest of the text needs a picture that is sent all the time. If B is
     * wrong, one last picture over SPI has to do. */
    con_init((void *)FRAME, FRAME_STRIDE, 24);
    con_clear();
    con_printf("Picture 1, Linux's setup: %s\n"
               "Picture 2, SPI: %s\nPicture 3, own setup: %s\n",
               linux_good ? "good" : "no", spi_good ? "good" : "no",
               ipu_good ? "good" : "no");
    if (!ipu_good)
    {
        con_printf("\nSent over SPI, so it doesn't change.\n"
                   "Power = restart. When the screen goes\n"
                   "dark, press Power again and hold it\n"
                   "for 2 seconds.\n");
        start_spi();
    }
    lcd_set_active(true);
    /* 1 is an extra, Rockbox doesn't use it yet */
    return spi_good && ipu_good ? 0 : -1;
}
#endif /* BOOTLOADER */
