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
/* The debug build as a serial port for a PC: what the black box records, live, so
 * that the last lines before a hang are on the PC. And a few commands, a fixed
 * list: nothing here writes memory, a register or a file, but debug.txt. With the
 * switch "usb console" off the PC gets the card, as in the normal build. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "thread.h"
#include "button.h"
#include "lcd.h"
#include "lcd-target.h"
#include "power.h"
#include "powermgmt.h"
#include "rbversion.h"
#include "usbstack/usb_serial.h"
#include "pcm-ypr0n.h"
#include "blackbox-internal.h"
#include "ramlog.h"

#define BACKLOG     100         /* events of each list that the PC gets first */
#define OPEN_US     50000       /* so long an operation may take before it shows */
#define KEY_MOST    3000        /* ms */
#define POWER_MOST  1000        /* ms, too short to ask for sleep or power off */
#define KEY_GAP     (HZ/5)      /* after each, so that they can't add up */

static volatile bool port_open, opened_again;
static char typed[256];         /* from the PC, a ring */
static volatile unsigned int typed_in, typed_out, typed_from;

static volatile int key;        /* pressed by the PC, until key_end */
static volatile long key_end;

static bool fast_too, quiet;
static uint32_t next[LISTS], log_at, lost;
static uint64_t now_us;         /* since the start, GPTCNT continued */
static uint32_t now_gpt;

/** From usb_serial.c, in the USB thread **/

void box_usb_open(bool open)
{
    port_open = open;
    key = 0;
    if (open)
        typed_from = typed_in;      /* half a command from before is nothing */
    opened_again = opened_again || open;
}

void box_usb_received(const unsigned char *data, int length)
{
    for (int i = 0; i < length && typed_in - typed_out < sizeof (typed); i++)
        typed[typed_in++ % sizeof (typed)] = data[i];
}

/** Buttons, as from button_read_device() **/

int box_usb_buttons(void)
{
    if (key && !TIME_BEFORE(current_tick, key_end))
        key = 0;
    return key;
}

/** To the PC **/

/* Waits a second at most: then the PC doesn't read, and it is left out */
static bool put(const char *text, int len)
{
    long end = current_tick + HZ;

    while (usb_serial_space() < len)
    {
        if (!port_open || !TIME_BEFORE(current_tick, end))
        {
            lost += len;
            return false;
        }
        sleep(1);
    }
    usb_serial_send((const unsigned char *)text, len);
    return true;
}

static bool say(const char *format, ...) ATTRIBUTE_PRINTF(1, 2);
static bool say(const char *format, ...)
{
    static char line[320];
    va_list ap;
    va_start(ap, format);
    int len = vsnprintf(line, sizeof (line), format, ap);
    va_end(ap);
    return put(line, MIN(len, (int)sizeof (line) - 1));
}

static void take_time(void)
{
    uint32_t gpt = GPTCNT;
    now_us += gpt - now_gpt;
    now_gpt = gpt;
}

/* An operation that has not ended yet waits a little for its end */
static bool still_open(const struct box_event *e)
{
    return ((e->kind == BOX_I2C || e->kind == BOX_SD) &&
            BOX_RESULT(e->a) == 0) || (e->kind == BOX_DATA && !(e->a >> 31));
}

static void tell_events(int list)
{
    struct box_event e;
    char line[180];
    uint32_t count = box_count(list), size = box_size(list);

    if (count - next[list] > size - size / 8)
    {
        say("E ... %lu left out\n",
            (unsigned long)(count - next[list] - size / 2));
        next[list] = count - size / 2;
    }
    for (int n = 0; n < 40 && next[list] != count; n++)
    {
        box_get(list, next[list], &e);
        take_time();
        uint32_t age = now_gpt - e.time;
        if (still_open(&e) && age < OPEN_US)
            break;
        uint64_t at = now_us - age;
        int len = box_line(line, sizeof (line), &e, 0,
                           (const struct box_live *)LIVE);
        line[len] = 0;
        const char *text = strchr(line, ' ');       /* without the age of 0 */
        if (!say("E %lu.%06lu%s\n", (unsigned long)(at / 1000000),
                 (unsigned long)(at % 1000000), text ? text : line))
            return;
        next[list]++;
    }
}

static void tell_log(void)
{
    char text[256];
    int len;

    while ((len = ramlog_since(&log_at, text, sizeof (text))) > 0)
        if (!put(text, len))
            return;
}

static void tell_status(void)
{
    uint32_t thread = LIVE->thread;

    take_time();
    say("S %lu.%03lu main %ld ms ago%s, now t%lu%s, irq %lu%s, tick at %lx, irq "
        "off at %lx, cpu %ld MHz, battery %d%% %d mV%s, sound ran dry %lu, "
        "longest wait %lu us, lost %lu\n",
        (unsigned long)(now_us / 1000000),
        (unsigned long)(now_us / 1000 % 1000),
        (long)(LIVE->tick - LIVE->progress) * (1000 / HZ),
        LIVE->waits ? " (waits for a button)" : "",
        (unsigned long)thread & 0xff, thread & 0x100 ? " idle" : "",
        (unsigned long)LIVE->irq & 0xff, LIVE->irq & 0x100 ? " handled" : "",
        (unsigned long)LIVE->tick_pc, (unsigned long)LIVE->irqs_off - 8,
        cpu_frequency / 1000000, battery_level(), battery_voltage(),
        power_input_present() ? " cable" : "", pcm_ypr0n_stats.underruns,
        pcm_ypr0n_stats.longest, (unsigned long)lost);
}

/** Commands **/

static void tell_info(void)
{
    const struct box_bank *mine = box_mine();

    if (mine)
        say("# Rockbox %.47s, session %lu\n", mine->head.version,
            (unsigned long)mine->head.session);
    else
        say("# Rockbox %s, no place in RAM to record\n", RBVERSION);
}

static void tell_threads(void)
{
    for (int i = 0; i < BOX_THREADS; i++)
    {
        const struct box_thread t = LIVE->threads[i];
        if (t.used != 1)
            continue;
        say("T t%d %.8s state %d pc %lx from %lx %lx %lx, stack free %d\n", i,
            t.name, t.state, (unsigned long)t.pc, (unsigned long)t.from[0],
            (unsigned long)t.from[1], (unsigned long)t.from[2], t.stack_free);
    }
}

/* A line of pixels, each blue, green and red, as base64. "=": as the line before it. */
static void tell_screen(void)
{
    static const char code[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static fb_data row[LCD_WIDTH];
    static char line[sizeof (row) / 3 * 4 + 16];

    say("P size %d %d\n", LCD_WIDTH, LCD_HEIGHT);
    for (int y = 0; y < LCD_HEIGHT; y++)
    {
        const fb_data *from = LCD_FRAMEBUF_ADDR(0, y);
        int len = snprintf(line, 16, "P %d ", y);

        if (y > 0 && !memcmp(row, from, sizeof (row)))
            line[len++] = '=';
        else
        {
            memcpy(row, from, sizeof (row));
            const unsigned char *p = (const unsigned char *)row;
            for (unsigned int i = 0; i < sizeof (row); i += 3, p += 3)
            {
                uint32_t v = p[0] << 16 | p[1] << 8 | p[2];
                for (int s = 18; s >= 0; s -= 6)
                    line[len++] = code[v >> s & 63];
            }
        }
        line[len++] = '\n';
        if (!put(line, len))
            break;
    }
    say("P end\n");
}

static void press(char *arg)
{
    static const struct { const char *name; int button; } names[] =
    {
        { "up", BUTTON_UP }, { "down", BUTTON_DOWN }, { "left", BUTTON_LEFT },
        { "right", BUTTON_RIGHT }, { "user", BUTTON_USER },
        { "menu", BUTTON_MENU }, { "back", BUTTON_BACK },
        { "power", BUTTON_POWER }, { "select", BUTTON_SELECT }
    };
    char *time = strchr(arg, ' ');
    int ms = 150;

    if (time)
    {
        *time++ = 0;
        ms = MAX(MIN(atoi(time), KEY_MOST), 30);
    }
    for (unsigned int i = 0; i < ARRAYLEN(names); i++)
        if (!strcasecmp(arg, names[i].name))
        {
            if (names[i].button == BUTTON_POWER)
                ms = MIN(ms, POWER_MOST);
            if (key || TIME_BEFORE(current_tick, key_end + KEY_GAP))
            {
                say("# not pressed, the last one is too short ago\n");
                return;
            }
            say("# button %s, %d ms\n", names[i].name, ms);
            key_end = current_tick + ms * HZ / 1000 + 1;
            key = names[i].button;
            return;
        }
    say("# no such button\n");
}

/* "name = on". Without anything: tells them all. */
static void change_switch(char *arg)
{
    char *value = strchr(arg, '=');

    if (value)
    {
        char *end = value;
        while (end > arg && end[-1] == ' ')
            end--;
        *end = 0;
        value++;
        while (*value == ' ')
            value++;
        const bool on = !strcasecmp(value, "on");
        for (int i = 0; i < SW_COUNT; i++)
            if (!strcasecmp(arg, box_switch_name(i)) &&
                (on || !strcasecmp(value, "off")))
            {
                if (SW_BY_HAND >> i & 1)
                    say("# not changed, only by hand: Switches in the start screen\n");
                else if (!box_switch_set(i, on))
                    say("# not changed, debug.txt can't be written\n");
                break;
            }
    }
    for (int i = 0; i < SW_COUNT; i++)
        say("# %s = %s\n", box_switch_name(i), box_on(i) ? "on" : "off");
}

static void command(char *line)
{
    char *arg = line + strcspn(line, " ");

    if (*arg)
        *arg++ = 0;
    box_text("usb cmd");
    if (!strcmp(line, "info"))
        tell_info();
    else if (!strcmp(line, "status"))
        tell_status();
    else if (!strcmp(line, "threads"))
        tell_threads();
    else if (!strcmp(line, "screen"))
        tell_screen();
    else if (!strcmp(line, "key"))
        press(arg);
    else if (!strcmp(line, "switch"))
        change_switch(arg);
    else if (!strcmp(line, "live"))
    {
        quiet = !strcmp(arg, "off");
        fast_too = !strcmp(arg, "fast");
        say("# live: %s\n", quiet ? "off" : fast_too ? "all" : "on");
    }
    else
        say("# info, status, threads, screen, key NAME [MS], switch [NAME = on], "
            "live on|off|fast\n");
}

static char command_line[80];
static unsigned int command_len;

static void read_commands(void)
{
    char *line = command_line;

    while (typed_out != typed_in && !opened_again)
    {
        char c = typed[typed_out++ % sizeof (typed)];
        if (c != '\n' && c != '\r')
        {
            if (command_len < sizeof (command_line) - 1)
                line[command_len++] = c;
            continue;
        }
        line[command_len] = 0;
        if (command_len)
            command(line);
        command_len = 0;
    }
}

static void begin(void)
{
    opened_again = false;
    typed_out = typed_from;
    command_len = 0;
    log_at = 0;
    for (int l = 0; l < LISTS; l++)
        next[l] = box_count(l) - MIN(box_count(l), (uint32_t)MIN(BACKLOG,
                                                   box_size(l) / 2));
    say("\n# YP-R0 debug console. The RAM log so far, then what happens\n");
    tell_info();
}

static void console_thread(void)
{
    long status = current_tick;

    now_us = current_tick * (1000000ull / HZ);
    now_gpt = GPTCNT;
    while (1)
    {
        sleep(port_open ? 1 : HZ/10);
        take_time();
        if (!port_open)
            continue;
        if (opened_again)
            begin();
        read_commands();
        if (quiet)
            continue;
        tell_log();
        for (int l = 0; l < LISTS; l++)
            if (l != LIST_FAST || fast_too)
                tell_events(l);
        if (!TIME_BEFORE(current_tick, status))
        {
            status = current_tick + HZ;
            tell_status();
        }
    }
}

void box_usb_start(void)
{
    static long stack[0x2000 / sizeof (long)];

    create_thread(console_thread, stack, sizeof (stack), 0, "console"
                  IF_PRIO(, PRIORITY_SYSTEM) IF_COP(, CPU));
}
