/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 The Rockbox team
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


/*
 * How fast is the card, and how much of the CPU does that take? In the debug
 * menu. Reading is done below the file system. Writing is a file of 8 MB, like
 * any other that Rockbox saves, which is compared and then removed.
 */

#include "config.h"
#include <stdio.h>
#include "system.h"
#include "kernel.h"
#include "string.h"
#include "button.h"
#include "core_alloc.h"
#include "file.h"
#include "font.h"
#include "lcd.h"
#include "sdmmc.h"
#include "storage.h"
#include "sd-target.h"
#include "ramlog.h"
#include "guarded_writes.h"

#define TEST_FILE       "/.rocknative/speed-test.tmp"
#define CHUNK           (128 * 1024)
#define SECTOR          512
#define SEQUENTIAL      (16 * 1024 * 1024)
#define WRITTEN         (8 * 1024 * 1024)

/* Gets what nobody else wants of the CPU, and counts it: its own turns come
 * right after each other then */
static volatile unsigned long nobody_us;
static volatile bool counting;

static void NORETURN_ATTR count_thread(void)
{
    unsigned long last = usec_timer();

    while (counting)
    {
        yield();
        unsigned long now = usec_timer();
        if (now - last < 20)
            nobody_us += now - last;
        last = now;
    }
    thread_exit();
}

static struct
{
    unsigned long us, nobody, started, nobody_then;
} sum;

static void go(void)
{
    sum.nobody_then = nobody_us;
    sum.started = usec_timer();
}

static void stop(void)
{
    sum.us += usec_timer() - sum.started;
    sum.nobody += nobody_us - sum.nobody_then;
}

static int line;

static void show(const char *what, uint32_t bytes, int times)
{
    const unsigned long us = MAX(sum.us, 1);
    const int busy = 100 - (int)((uint64_t)MIN(sum.nobody, us) * 100 / us);
    char text[48];

    if (times)
        snprintf(text, sizeof(text), "%s %lu us, CPU %d%%", what, us / times,
                 busy);
    else
        snprintf(text, sizeof(text), "%s %lu kB/s, CPU %d%%", what,
                 (unsigned long)((uint64_t)bytes * 1000000 / 1024 / us), busy);
    ramlog_puts(text);
    lcd_puts(0, line++, text);
    lcd_update();
    memset(&sum, 0, sizeof(sum));
}

static void say(const char *text)
{
    ramlog_puts(text);
    lcd_puts(0, line++, text);
    lcd_update();
}

static bool read_test(uint8_t *buf, const char *what, int sectors, int count,
                      bool jump)
{
    const uint32_t all = card_get_info_target(0)->numblocks;
    uint32_t at = 0, x = current_tick | 1;

    for (int i = 0; i < count; i++)
    {
        if (jump)
        {
            x = x * 1664525 + 1013904223;
            at = (x >> 3) % (all - sectors);
        }
        wdt_work();
        go();
        int rc = storage_read_sectors(IF_MD(0,) at, sectors, buf);
        stop();
        if (rc)
        {
            memset(&sum, 0, sizeof(sum));
            say("read error");
            return false;
        }
        at += sectors;
    }
    show(what, sectors * SECTOR * count, jump ? count : 0);
    return true;
}

#ifdef HAVE_GUARDED_WRITES
static uint32_t fill(uint32_t *buf, uint32_t x)
{
    for (int i = 0; i < CHUNK / 4; i++)
        buf[i] = x = x * 1664525 + 1013904223;
    return x;
}

static bool same(const uint32_t *buf, uint32_t *seed)
{
    uint32_t x = *seed;
    for (int i = 0; i < CHUNK / 4; i++)
        if (buf[i] != (x = x * 1664525 + 1013904223))
            return false;
    *seed = x;
    return true;
}

static const char * write_test(uint8_t *buf)
{
    const uint32_t seed = usec_timer();
    const char *why = NULL;
    uint32_t x = seed;

    /* Room for it, and as much again: a full card ends all writing */
    if (!sdguard_on())
        return "writing is off";
    if ((uint64_t)sdguard_free_clusters() * sdguard_get_layout()->cluster_sectors
            * SECTOR < 2 * WRITTEN + 4 * 1024 * 1024)
        return "the card is too full";

    int fd = open(TEST_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return "no file";
    for (int i = 0; i < WRITTEN / CHUNK && !why; i++)
    {
        x = fill((uint32_t *)(void *)buf, x);
        wdt_work();
        go();
        if (write(fd, buf, CHUNK) != CHUNK)
            why = "write error";
        stop();
    }
    go();
    if (close(fd) < 0 && !why)
        why = "write error";
    stop();
    if (!why)
    {
        show("write", WRITTEN, 0);
        fd = open(TEST_FILE, O_RDONLY);
        x = seed;
        for (int i = 0; i < WRITTEN / CHUNK && !why; i++)
        {
            wdt_work();
            go();
            if (read(fd, buf, CHUNK) != CHUNK)
                why = "it can't be read";
            stop();
            if (!why && !same((const uint32_t *)(void *)buf, &x))
                why = "IT IS NOT WHAT WAS WRITTEN";
        }
        if (fd >= 0)
            close(fd);
        if (!why)
            show("file back", WRITTEN, 0);
    }
    remove(TEST_FILE);
    memset(&sum, 0, sizeof(sum));
    return why ? why : "the file was right";
}
#endif

bool dbg_sd_speed(void)
{
    static long stack[DEFAULT_STACK_SIZE / sizeof(long)];
    const int handle = core_alloc(CHUNK + CACHEALIGN_SIZE);
    char text[40];

    if (handle <= 0)
        return false;
    core_pin(handle);
    uint8_t *buf = (uint8_t *)CACHEALIGN_UP((uintptr_t)core_get_data(handle));

    lcd_setfont(FONT_SYSFIXED);
    lcd_clear_display();
    line = 0;
    memset(&sum, 0, sizeof(sum));

    counting = true;
    create_thread(count_thread, stack, sizeof(stack), 0, "count"
                  IF_PRIO(, NUM_PRIORITIES - 1) IF_COP(, CPU));

    /* The clock goes up with the first read if the last write is a while ago */
    storage_read_sectors(IF_MD(0,) 0, 1, buf);
    snprintf(text, sizeof(text), "SD card at %lu kHz, %u errors",
             (unsigned long)sd_ypr0n_bus_clock() / 1000, sd_ypr0n_errors());
    say(text);
    if (read_test(buf, "128 kB:", CHUNK / SECTOR, SEQUENTIAL / CHUNK, false) &&
        read_test(buf, "32 kB: ", 64, SEQUENTIAL / 32768, false) &&
        read_test(buf, "4 kB anywhere:", 8, 500, true) &&
        read_test(buf, "512 B anywhere:", 1, 500, true))
    {
#ifdef HAVE_GUARDED_WRITES
        lcd_puts(0, line++, "Select: write 8 MB, and remove it");
        lcd_puts(0, line++, "any other button: done");
        lcd_update();
        button_clear_queue();
        if ((button_get(true) & ~BUTTON_REPEAT) == BUTTON_SELECT)
            say(write_test(buf));
#endif
    }
    snprintf(text, sizeof(text), "%u errors", sd_ypr0n_errors());
    say(text);
    counting = false;
    core_free(handle);

    button_clear_queue();
    while (button_get(true) != (BUTTON_BACK | BUTTON_REL));
    lcd_setfont(FONT_UI);
    return false;
}
