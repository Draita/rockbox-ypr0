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
#include <stdio.h>
#include "config.h"
#include "system.h"
#include "../kernel-internal.h"
#include "button.h"
#include "adc.h"
#include "power.h"
#include "ascodec.h"
#include "string.h"
#include "imx37.h"
#include "gpio-imx37.h"
#include "i2c-imx37.h"
#include "ascodec-target.h"
#include "backlight-target.h"
#include "lcd-target.h"
#include "console-ypr0n.h"
#include "loader-info.h"
#include "native-start.h"
#include "ramlog.h"

/* The start menu. One program for two places: started by nativeboot from the
 * running Linux, for now, and later by MBoot before Linux. Only the hand-over
 * data tell them apart. See utils/ypr0tools/startmenu. */

#define MENU_TIME       55          /* seconds without a key: switch off */
#define MENU_MAX        300         /* in all, e.g. for a pin that floats */
#define POWER_TIME      20          /* to hold Power for the restart */
#define PAGE_TIME       20
#define HANG_TIME       45          /* less than the loader's watchdog, 60 */
#define DEBOUNCE        (HZ/20)     /* ticks, as no_press_tick() in Rockbox */
#define MIN_BATTERY     3623        /* mV, as nativeboot */

/* Our loader leaves hand-over data. MBoot has its page table there. */
static bool from_linux;

/** For the guard, the first thing that runs before Linux: what was being done
 ** when the player restarted. As in its guard.h. **/
#define MARKER          ((volatile uint32_t *)(0x4041f800 + NOCACHE_BASE))
#define MARKER_MAGIC    0x4b4d3052  /* "R0MK" in memory */
#define STEP_NONE       0
#define STEP_MENU       1
#define STEP_LOADING    2
#define STEP_LINUX      16          /* LightROM at the next start */

static void set_marker(uint32_t step)
{
    volatile uint32_t *m = MARKER;
    uint32_t count = 0;

    if (m[0] == MARKER_MAGIC && m[3] == ~(m[0] ^ m[1] ^ m[2]))
        count = m[1];
    m[0] = 0;
    m[1] = count;
    m[2] = step;
    m[3] = ~(MARKER_MAGIC ^ count ^ step);
    m[0] = MARKER_MAGIC;
}

/** Buttons **/

static volatile int pressed;        /* since the last look */
static volatile int unfed;          /* ticks */

/* Each button by itself, so that a stuck one doesn't block the others. A press
 * is: up, down, up again, each for 50 ms, so it counts when it is let go. That
 * leaves out most of what a floating pin does. */
static void button_tick(void)
{
    static struct { unsigned char down, ticks, step; } keys[9];
    int now = button_read_device();

    for (unsigned int i = 0; i < ARRAYLEN(keys); i++)
    {
        if (keys[i].down != (now >> i & 1))
        {
            keys[i].down ^= 1;
            keys[i].ticks = 0;
        }
        else if (++keys[i].ticks == DEBOUNCE &&
                 keys[i].down == (keys[i].step & 1) && ++keys[i].step == 3)
        {
            keys[i].step = 1;       /* it is up */
            pressed |= 1 << i;
        }
    }

    /* As the watchdog, but also if that should not run */
    if (++unfed > HANG_TIME * HZ)
    {
        ramlog_puts("menu: hangs, restart");
        system_reboot();
    }
}

static void feed(void)
{
    unfed = 0;
    if (REG16(WDOG1_BASE_ADDR) & (1 << 2))  /* it runs */
        wdt_feed();
}

/* The buttons that were pressed, 0 after `ticks` */
static int wait_button(int ticks)
{
    long end = current_tick + ticks;

    while (1)
    {
        int oldlevel = disable_irq_save();
        int keys = pressed;
        pressed = 0;
        restore_irq(oldlevel);

        feed();
        if (keys || !TIME_BEFORE(current_tick, end))
            return keys;
        sleep(1);
    }
}

/** Screen **/

#define LINE        20              /* pixels, for text of twice the size */
#define COLUMNS     19

static void send(int y, int height)
{
    if (!panel_write_rect((uint8_t *)FRAME + y * FRAME_STRIDE, FRAME_STRIDE,
                          0, y, LCD_WIDTH, height))
        ramlog_puts("menu: SPI timed out");
}

/* One line across the screen, not sent yet */
static void draw_line(int y, int height, const char *text, bool invert)
{
    memset((char *)FRAME + y * FRAME_STRIDE, invert ? 0xff : 0,
           height * FRAME_STRIDE);
    con_big_invert(6, y + (height - 16) / 2, 2, text, invert);
}

static void draw_page(const char *title, const char *text)
{
    char line[COLUMNS + 1];

    memset((char *)FRAME, 0, FRAME_BYTES);
    con_big(6, 8, 2, title);
    memset((char *)FRAME + 30 * FRAME_STRIDE, 0xff, 2 * FRAME_STRIDE);

    for (int y = 44; *text && y <= LCD_HEIGHT - 16; y += LINE)
    {
        int n = 0;
        for (; *text && *text != '\n'; text++)
            if (n < COLUMNS)
                line[n++] = *text;
        line[n] = 0;
        con_big(6, y, 2, line);
        if (*text)
            text++;
    }
}

static void show_page(const char *title, const char *text)
{
    ramlog_printf("menu: page %s", title);
    draw_page(title, text);
    send(0, LCD_HEIGHT);
}

/** What can be chosen **/

/* MBoot's own pin (0xf4c): with external power it doesn't want Power held */
static bool external_power(void)
{
    return gpio_read(1, 26);
}

static void NORETURN_ATTR start_lightrom(void)
{
    if (!external_power())
    {
        show_page("LightROM", "Now hold the\nPOWER button, until\n"
                  "the logo shows.\n\n"
                  "If you don't, the\nplayer switches off\nin 20 seconds.");
        /* As it is now: one that is stuck will do */
        for (int i = 0, held = 0; i < POWER_TIME * 20 && held < 6; i++)
        {
            feed();
            held = external_power() ||
                   (button_read_device() & BUTTON_POWER) ? held + 1 : 0;
            sleep(HZ/20);
        }
    }
    show_page("LightROM", "Restarting...\n\nKeep holding POWER\n"
              "until the logo\nshows.");
    ramlog_puts("menu: restart for LightROM");
    set_marker(STEP_LINUX);
    system_reboot();
    while (1);
}

static void NORETURN_ATTR switch_off(void)
{
    show_page("Switch off", "Switching off...");
    set_marker(STEP_NONE);
    power_off();
    while (1);
}

static void start_rockbox(void)
{
    const char *bad = NULL;
    int mv = 0;

    show_page("Rockbox", "Loading...");
    set_marker(STEP_LOADING);
    if (!pmu_identified())
        bad = "The power chip\ndoesn't answer.";
    else if (external_power() || power_input_status() != POWER_INPUT_NONE)
        bad = "Unplug the cable\nfirst.";
    else if ((mv = adc_read(ADC_BATTERY) * ADC_BATTERY_MV) < MIN_BATTERY ||
             mv > 4400)
        bad = "The battery is too\nlow. Charge it\nfirst.";
    ramlog_printf("menu: battery %d mV", mv);
    if (!bad)
        bad = native_start();
    set_marker(STEP_MENU);

    ramlog_printf("menu: not started: %s", bad);
    char text[200];
    snprintf(text, sizeof (text), "Not started.\n\n%s\n\n\nPress any button", bad);
    show_page("Rockbox", text);
    wait_button(0);     /* forget what was pressed meanwhile */
    wait_button(PAGE_TIME * HZ);
}

/** Menu **/

enum { ITEM_ROCKBOX, ITEM_LIGHTROM, ITEM_OFF };
static const char * const items[] =
    { "Rockbox, no Linux", "LightROM", "Switch off" };

#define ITEM_Y(i)       (52 + (i) * 44)
#define ITEM_HEIGHT     36
#define COUNT_Y         200

static void draw_item(int i, int selected)
{
    draw_line(ITEM_Y(i), ITEM_HEIGHT, items[i], i == selected);
}

/* For finding dead buttons: what the pins read now (0 = pressed, Power 1) and
 * how they are set up. Two small lines at the bottom. */
#define PINS_Y          284
static void draw_pins(void)
{
    static const uint16_t pads[] = { 0x3a8, 0x3b0, 0x3b4, 0x3b8 };
    char text[41];
    int len = 0;

    memset((char *)FRAME + PINS_Y * FRAME_STRIDE, 0, 32 * FRAME_STRIDE);
    snprintf(text, sizeof (text), "U%d D%d M%d L%d R%d B%d u%d m%d P%d",
             gpio_read(3, 9), gpio_read(3, 8), gpio_read(3, 5),
             gpio_read(2, 28), gpio_read(3, 7), gpio_read(2, 29),
             gpio_read(2, 30), gpio_read(2, 31), gpio_read(2, 16));
    con_big(6, PINS_Y, 1, text);
    for (unsigned int i = 0; i < ARRAYLEN(pads); i++)
        len += snprintf(text + len, sizeof (text) - len, "%lx/%lx ",
                (unsigned long)REG32(IOMUXC_BASE_ADDR + pads[i] - 0x260),
                (unsigned long)REG32(IOMUXC_BASE_ADDR + pads[i]));
    con_big(6, PINS_Y + 10, 1, text);
    snprintf(text, sizeof (text), "dir %lx  %s",
             (unsigned long)REG32(GPIO3_BASE_ADDR + 0x04),
             from_linux ? "from LightROM" : "before Linux");
    con_big(6, PINS_Y + 20, 1, text);
    send(PINS_Y, 32);
}

/* Switches off when nobody chooses, as the buttons may not work: that
 * always ends. A restart would need Power held. */
static int menu(void)
{
    int selected = 0, shown = -1;
    long last = current_tick;

    draw_page("START MENU", "");
    for (unsigned int i = 0; i < ARRAYLEN(items); i++)
        draw_item(i, selected);
    con_big(6, 240, 2, "Up/Down, then the");
    con_big(6, 260, 2, "middle or Power");
    send(0, LCD_HEIGHT);
    draw_pins();
    int pins = button_read_device();

    while (1)
    {
        int left = MENU_TIME - (current_tick - last) / HZ;
        if (left <= 0 || current_tick >= MENU_MAX * HZ)
        {
            ramlog_puts("menu: nobody chose");
            return ITEM_OFF;
        }
        if (left != shown)
        {
            char text[COLUMNS + 1];
            snprintf(text, sizeof (text), "Switch off in %d s", left);
            draw_line(COUNT_Y, LINE, text, false);
            send(COUNT_Y, LINE);
            shown = left;
        }

        int now = button_read_device();
        if (now != pins)
        {
            pins = now;
            draw_pins();
        }

        int keys = wait_button(HZ/10);
        if (!keys)
            continue;
        last = current_tick;
        if (keys & (BUTTON_SELECT | BUTTON_POWER))
            return selected;
        if (keys & (BUTTON_UP | BUTTON_DOWN))
        {
            int old = selected, n = ARRAYLEN(items);
            selected = (selected + (keys & BUTTON_UP ? n - 1 : 1)) % n;
            draw_item(old, selected);
            send(ITEM_Y(old), ITEM_HEIGHT);
            draw_item(selected, selected);
            send(ITEM_Y(selected), ITEM_HEIGHT);
        }
    }
}

/* Held since before the menu started: most of 10 looks in 100 ms */
static bool middle_held(void)
{
    int held = 0;

    for (int i = 0; i < 10; i++)
    {
        sleep(HZ/100);
        held += !!(button_read_device() & BUTTON_SELECT);
    }
    return held > 5;
}

/* The guard's marker says MENU at a normal start. Anything else: the last
 * start failed. */
static bool normal_start(void)
{
    volatile uint32_t *m = MARKER;

    return m[0] == MARKER_MAGIC && m[3] == ~(m[0] ^ m[1] ^ m[2]) &&
           m[2] == STEP_MENU;
}

int main(void)
{
    system_init();
    from_linux = loader_info_get() != NULL;
    feed();
    ramlog_printf("menu: started %s", from_linux ? "from Linux" : "before Linux");
    /* For the report of a crash; system_exception_wait() sends it */
    con_init((void *)FRAME, FRAME_STRIDE, 24);

    iomux_set(PAD_AUD3_BB_FS, IOMUX_ALT4, IOMUX_KEEP);
    gpio_mute(true);
    button_init_device();

    kernel_init();
    i2c_init();
    power_init();
    enable_irq();
    adc_init();
    tick_add_task(button_tick);

    /* The way over SPI, the same in both places. The panel's memory is filled
     * before the display goes on. */
    memset((void *)FRAME, 0, FRAME_BYTES);
    backlight_hw_dark(true);    /* a panel in reset is white */
    bool screen = panel_setup(false);
    send(0, LCD_HEIGHT);
    screen = panel_display_on() && screen;
    backlight_hw_dark(false);
    ramlog_printf("menu: screen %s", screen ? "on" : "FAILED");

    /* After MBoot straight to Rockbox. The menu is for the middle button, a
     * start that failed, and when Rockbox can't be started. */
    if (!from_linux && normal_start() && !middle_held())
        start_rockbox();

    /* A few times at most: then something keeps pressing buttons */
    for (int i = 0; i < 10; i++)
    {
        int choice = menu();

        ramlog_printf("menu: %s", items[choice]);
        if (choice == ITEM_LIGHTROM)
            break;
        if (choice == ITEM_OFF)
            switch_off();
        start_rockbox();
    }
    start_lightrom();
}
