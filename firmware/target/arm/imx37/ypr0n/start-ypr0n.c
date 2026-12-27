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
/* Drawing from the tick and the list of threads come from the test version
 * freezelog-ypr0n.c (branch freeze-log). No locks, no memory, no card here. */

#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "thread.h"
#include "backlight.h"
#include "lcd.h"
#include "guarded_writes.h"
#include "console-ypr0n.h"
#include "crash-ypr0n.h"
#include "i2c-imx37.h"
#include "lcd-target.h"
#include "marker-ypr0n.h"
#include "ramlog.h"
#include "start-ypr0n.h"
#include "blackbox-ypr0n.h"
#include "../../../../kernel/thread-internal.h"

#define SHOW_TICKS      (HZ*8)
#define LIMIT_TICKS     (HZ*90)
#define LONGEST_TICKS   (HZ*60*15)
#define WATCHDOG_S      100         /* if the tick is what hangs */

/* The step, from the first one on: when even the interrupts stop, this is what
 * is left to see */
#define STEP_LINE       (CON_LINES - 3)

/* On the screen, below the logo: a line with the step, the threads two by
 * two, and the end of the RAM log in what is left */
#define TOP             8
#define THREAD_LINES    7
#define LOG_TOP         (TOP + 1 + THREAD_LINES)
#define LOG_LINES       (CON_LINES - LOG_TOP)

static bool running, menu_next, shown;
static const char *step = "system";
static long since;                  /* tick; the limits count from here */
static char lines[CON_LINES - TOP][CON_COLS + 1];

bool start_running(void)
{
    return running;
}

void start_step(const char *text)
{
    step = text;
    box_text(text);
    if (!running)
        return;
    if (*text != '<')
        ramlog_printf("%ld ms: %s", current_tick * (1000 / HZ), text);
    if (lcd_active() && !shown)
    {
        int oldlevel = disable_irq_save();  /* the tick draws too */
        con_init((void *)FRAME, FRAME_STRIDE, 24);
        con_status(STEP_LINE, "%s", text);
        con_init(NULL, 0, 0);
        restore_irq(oldlevel);
    }
#ifdef START_TEST /* 1: waits for ever, 2: a loop, 3: without interrupts */
    if (!strcmp(text, ">settings_load"))
    {
        if (START_TEST == 3)
            disable_interrupt(IRQ_FIQ_STATUS);
        while (1)
            if (START_TEST == 1)
                sleep(HZ);
    }
#endif
}

void start_begin(void)
{
    struct start_marker marker;

    running = true;
    wdt_arm(WATCHDOG_S);
    /* The guard counts the starts in a row that failed, this one included.
     * battery_tick() takes it back after half a minute, and so do a clean
     * switch-off and a sleep. */
    if (marker_get(&marker) && marker.step == STEP_ROCKBOX && marker.count >= 2)
    {
        marker_set_step(STEP_LINUX);
        ramlog_puts("start: the last one failed. If this does too: LightROM");
    }
}

void start_menu_next(void)
{
    menu_next = true;
}

#ifdef YPR0N_BOX
static bool draw_again;
#endif

void start_button_wait(void)
{
#ifdef YPR0N_BOX
    if (draw_again)
    {
        draw_again = false;
        lcd_update();
    }
#endif
    if (running && menu_next)
        start_end();
}

void start_end(void)
{
    if (!running)
        return;
    running = false;
#ifdef HAVE_GUARDED_WRITES
    if (current_tick - since >= LIMIT_TICKS)
        sdguard_hold(false);    /* start_tick() held it */
#endif
    wdt_arm(127);
    ramlog_printf("start: %ld ms", current_tick * (1000 / HZ));
    lcd_update();       /* over what was drawn here, past the framebuffer */
}

void start_gets_on(void)
{
    if (!running || TIME_AFTER(current_tick, LONGEST_TICKS))
        return;
    since = current_tick;
    wdt_arm(WATCHDOG_S);
}

/* The end of the log, long lines cut into pieces of a screen's width */
static void take_log(void)
{
    const struct ramlog_head *head = ramlog_find();
    int row = LOG_LINES;

    if (!head)
        return;
    const char *text = (const char *)(head + 1);
    int end = head->length;

    while (row > 0 && end > 0)
    {
        if (text[end - 1] == '\n')
            end--;
        int from = end;
        while (from > 0 && text[from - 1] != '\n')
            from--;
        /* the last piece first */
        for (int n = (MAX(end - from, 1) - 1) / CON_COLS; n >= 0 && row > 0; n--)
        {
            char *to = lines[LOG_TOP - TOP + --row];
            int at = from + n * CON_COLS, len = MIN(end - at, CON_COLS);
            for (int i = 0; i < len; i++)
                to[i] = text[at + i];
            to[len] = 0;
        }
        end = from;
    }
}

static void take_threads(void)
{
    static const char states[] = "KRBSTF?";     /* STATE_x in thread.h */
    int n = 0;

    for (unsigned int i = 0; i < MAXTHREADS && n < THREAD_LINES * 2; i++)
    {
        const struct thread_entry *t = __thread_slot_entry(i);
        if (!t || t->state == STATE_KILLED)
            continue;
        snprintf(lines[1 + n / 2] + (n & 1) * (CON_COLS / 2), CON_COLS / 2 + 1,
                 "%-9.9s%c %8lx ", t->name ? t->name : "?",
                 states[MIN(t->state, sizeof (states) - 2)],
                 (unsigned long)t->context.lr);
        n++;
    }
}

/* One line per tick, so that no interrupt takes long. A new look each second. */
static void show(long ticks)
{
    unsigned int row = ticks % HZ;

    if (row == 0)
    {
        memset(lines, 0, sizeof (lines));
#ifdef YPR0N_BOX
        if (!running)
            snprintf(lines[0], sizeof (lines[0]), "STUCK for %ld s. Photo, please",
                     ticks / HZ + 8);
        else
#endif
        snprintf(lines[0], sizeof (lines[0]), "Start: %ld s, at %s",
                 current_tick / HZ, step);
        take_threads();
        take_log();
        backlight_on();             /* or the screen goes off */
    }
    if (row < ARRAYLEN(lines))
    {
        con_init((void *)FRAME, FRAME_STRIDE, 24);
        con_status(TOP + row, "%s", lines[row]);
        con_init(NULL, 0, 0);       /* a crash only goes to the log, as before */
    }
}

#ifdef YPR0N_BOX
void start_show_hang(long ticks)
{
    if (lcd_active())
        show(ticks);
}

void start_hang_over(void)
{
    draw_again = true;
}
#endif

void start_tick(void)
{
    if (!running)
        return;

    long ticks = current_tick - since;
    if (ticks < SHOW_TICKS)
        return;
    if (ticks == SHOW_TICKS)
    {
        ramlog_printf("start: no menu after %ld s, at %s", current_tick / HZ,
                      step);
        wdt_log_hang();
        shown = true;
    }
    if (lcd_active())
        show(ticks);
    if (ticks < LIMIT_TICKS)
        return;

    if (ticks == LIMIT_TICKS)
    {
        ramlog_printf("start: gives up, at %s", step);  /* see crash_look() */
        box_end(BOX_GAVE_UP);
        wdt_log_hang();
    }
#ifdef HAVE_GUARDED_WRITES
    /* a write which is under way gets some time, as in battery_tick() */
    if (sdguard_hold(true) && ticks < LIMIT_TICKS + HZ*5)
        return;
#endif
    if (i2c_busy() && ticks < LIMIT_TICKS + HZ*6)
        return;
    system_reboot();
}
