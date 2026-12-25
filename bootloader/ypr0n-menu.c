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
#include "file.h"
#include "file_internal.h"
#include "disk.h"
#include "storage.h"
#include "crc32.h"
#include "imx37.h"
#include "gpio-imx37.h"
#include "i2c-imx37.h"
#include "ascodec-target.h"
#include "sd-target.h"
#include "lcd-target.h"
#include "console-ypr0n.h"
#include "loader-info.h"
#include "ramlog.h"

/* The start menu. One program for two places: started by nativeboot from the
 * running Linux, for now, and later by MBoot before Linux. Only the hand-over
 * data tell them apart. See utils/ypr0tools/startmenu. */

#define MENU_TIME       10          /* seconds without a key: LightROM */
#define MENU_MAX        60          /* with keys, e.g. one that bounces */
#define POWER_TIME      20          /* to hold Power for the restart */
#define PAGE_TIME       20
#define HANG_TIME       45          /* less than the loader's watchdog, 60 */
#define DEBOUNCE        3           /* ticks */
#define MIN_BATTERY     3623        /* mV, as nativeboot */

#define ROCKBOX_FILE    "/.rocknative/rockbox.r0n"

void menu_jump(const void *source, uint32_t size, uint32_t target)
    NORETURN_ATTR;

/* Our loader leaves hand-over data. MBoot has its page table there. */
static bool from_linux;

/** For the guard, the first thing that runs before Linux: what was being done
 ** when the player restarted. As in its guard.h. **/
#define MARKER          ((volatile uint32_t *)(0x4041f800 + NOCACHE_BASE))
#define MARKER_MAGIC    0x4b4d3052  /* "R0MK" in memory */
#define STEP_NONE       0
#define STEP_MENU       1
#define STEP_LOADING    2
#define STEP_ROCKBOX    3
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

static volatile int pressed;        /* went down since the last look */
static volatile int unfed;          /* ticks */

/* Each button by itself, so that a stuck one doesn't block the others. One
 * that is held from the start counts only after it was let go. */
static void button_tick(void)
{
    static int state = BUTTON_MAIN;
    static unsigned char changed[9];
    int now = button_read_device();

    for (unsigned int i = 0; i < ARRAYLEN(changed); i++)
    {
        if (!((now ^ state) >> i & 1))
            changed[i] = 0;
        else if (++changed[i] >= DEBOUNCE)
        {
            changed[i] = 0;
            state ^= 1 << i;
            pressed |= state & 1 << i;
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

/* The buttons that went down, 0 after `ticks` */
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

/* The whole file to LOAD_BASE. NULL if it is there, or what is wrong. */
static const char *load_file(const char *name, uint32_t *size)
{
    static bool started;
    const char *bad = NULL;

    if (!started)
    {
        filesystem_init();
        storage_init();
        started = true;
        sleep(HZ/10);
    }
    if (!sd_ypr0n_inserted())
        return "No SD card in the\nplayer.";
    feed();
    if (disk_mount_all() <= 0)
        return "The SD card can't\nbe read.";
    feed();

    int fd = open(name, O_RDONLY);
    if (fd < 0)
        return "Not on the SD card:\n.rocknative/\n  rockbox.r0n";

    off_t length = lseek(fd, 0, SEEK_END);
    if (length < 64 || length > LOAD_MAX || lseek(fd, 0, SEEK_SET) != 0)
        bad = "The file has a\nwrong size.";
    for (off_t done = 0; !bad && done < length; )
    {
        int want = MIN(length - done, 0x10000);
        feed();
        if (read(fd, (char *)LOAD_BASE + done, want) != want)
            bad = "The file can't be\nread completely.";
        done += want;
    }
    close(fd);
    *size = length;
    return bad;
}

/* The image checks of nativeboot.c */
static const char *check_rockbox(uint32_t *size)
{
    const uint32_t *image = (uint32_t *)LOAD_BASE;
    const uint32_t *head = image + IMAGE_MAGIC_OFFSET / 4;
    uint32_t length = *size - 8, tail[2];

    memcpy(tail, (char *)LOAD_BASE + length, sizeof (tail));
    if (head[0] != IMAGE_MAGIC || head[1] != 0x40008000 ||
        head[3] != IMAGE_KIND_ROCKBOX)
        return "rockbox.r0n is not\nRockbox for this\nplayer.";
    if (head[4] != LOADER_INFO_VERSION)
        return "rockbox.r0n is for\nanother version.";
    if (head[2] != length || tail[0] != IMAGE_TRAILER_MAGIC ||
        tail[1] != ~crc_32r(image, length, 0xffffffff))
        return "rockbox.r0n is\ndamaged.\n\nCopy it to the\ncard again.";
    *size = length;
    return NULL;
}

/* Only returns if it can't: with the reason. The start before Linux, which has
 * to set up more hardware, is to replace this one. */
const char *native_start(void) __attribute__((weak));
const char *native_start(void)
{
    uint32_t size;

    if (!from_linux)
        return "Not possible yet\nbefore Linux.";

    const char *bad = load_file(ROCKBOX_FILE, &size);
    if (!bad)
        bad = check_rockbox(&size);
    if (bad)
        return bad;

    ramlog_printf("menu: starting Rockbox, %lu bytes", (unsigned long)size);
    set_marker(STEP_ROCKBOX);
    feed();
    disable_interrupt(IRQ_FIQ_STATUS);
    menu_jump((void *)LOAD_BASE, size, 0x40008000);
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

static const char * const items[] =
    { "LightROM", "Rockbox, no Linux", "Switch off" };

#define ITEM_Y(i)       (52 + (i) * 44)
#define ITEM_HEIGHT     36
#define COUNT_Y         200

static void draw_item(int i, int selected)
{
    draw_line(ITEM_Y(i), ITEM_HEIGHT, items[i], i == selected);
}

/* LightROM when nobody chooses */
static int menu(void)
{
    int selected = 0, shown = -1;
    long start = current_tick, last = start;

    draw_page("START MENU", "");
    for (unsigned int i = 0; i < ARRAYLEN(items); i++)
        draw_item(i, selected);
    con_big(6, 240, 2, "Up/Down, then the");
    con_big(6, 260, 2, "middle button");
    con_big(6, 302, 1, from_linux ? "Started from LightROM (test)" :
                                    "Started before Linux");
    send(0, LCD_HEIGHT);

    while (1)
    {
        int left = MENU_TIME - (current_tick - last) / HZ;
        if (left <= 0 || TIME_AFTER(current_tick, start + MENU_MAX * HZ))
        {
            ramlog_puts("menu: nobody chose");
            return 0;
        }
        if (left != shown)
        {
            char text[COLUMNS + 1];
            snprintf(text, sizeof (text), "LightROM in %d s", left);
            draw_line(COUNT_Y, LINE, text, false);
            send(COUNT_Y, LINE);
            shown = left;
        }

        int keys = wait_button(HZ/10);
        if (!keys)
            continue;
        last = current_tick;
        if (keys & BUTTON_SELECT)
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
    bool screen = panel_setup(false);
    send(0, LCD_HEIGHT);
    screen = panel_display_on() && screen;
    ramlog_printf("menu: screen %s", screen ? "on" : "FAILED");

    /* A few times at most: then something keeps pressing buttons */
    for (int i = 0; i < 10; i++)
    {
        int choice = menu();

        ramlog_printf("menu: %s", items[choice]);
        if (choice == 0)
            break;
        if (choice == 2)
            switch_off();
        start_rockbox();
    }
    start_lightrom();
}
