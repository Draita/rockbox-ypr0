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
/* Self test of the debug build: does by itself, in random order, what freezes
 * came with, until a button is pressed. Reads the card, writes only in its own
 * folder and Rockbox's own settings, through sd-guard and up to a limit. No
 * sleep, no restart, nothing with charging or voltage. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "ata_idle_notify.h"
#include "audio.h"
#include "backlight.h"
#include "button.h"
#include "crc32.h"
#include "dir.h"
#include "file.h"
#include "filetypes.h"
#include "guarded_writes.h"
#include "lcd.h"
#include "misc.h"
#include "playlist.h"
#include "power.h"
#include "powermgmt.h"
#include "settings.h"
#include "sound.h"
#include "splash.h"
#include "storage.h"
#include "string-extra.h"
#include "timefuncs.h"
#include "box_debug.h"
#include "blackbox-ypr0n.h"
#include "ramlog.h"

#define TEST_DIR        "/.rocknative/debug/test"
#define TEST_FILE       TEST_DIR "/test.bin"
#define PIECE           64                  /* sectors */
#define REGION          (PIECE * 64)        /* 2 MB, read twice */
#define WRITE_LIMIT     (64 * 1024 * 1024)  /* bytes, in all */
#define SAVE_LIMIT      500
#define STEPS_IN_ROUND  20
#define TRACKS          10
#define FOLDERS         200
#define LOW_BATTERY     20                  /* without a cable */
#define LOW_WITH_CABLE  10

static struct
{
    unsigned long steps, rounds, regions, errors, saves;
    unsigned long written;
    sector_t next, total;
    uint32_t random;
    const char *doing;
    char stop[40];
    int tracks;
} t;

static unsigned char buffer[PIECE * 512] __attribute__((aligned(32)));

static unsigned int rnd(unsigned int below)
{
    t.random ^= t.random << 13;
    t.random ^= t.random >> 17;
    t.random ^= t.random << 5;
    return t.random % below;
}

static void failed(const char *what, unsigned long where)
{
    t.errors++;
    box_text("ST ERROR");
    ramlog_printf("self test: ERROR, %s at %lu, step %lu", what, where, t.steps);
}

static void draw(void)
{
    unsigned long percent = t.total ? (uint64_t)t.next * 100 / t.total : 0;

    lcd_clear_display();
    lcd_putsf(0, 0, "DEBUG: self test");
    lcd_putsf(0, 1, "Any button stops it");
    lcd_putsf(0, 3, "Round %lu, step %lu", t.rounds + 1, t.steps);
    lcd_putsf(0, 4, "Now: %s", t.doing);
    lcd_putsf(0, 5, "Card read: %lu MB", t.regions * (REGION / 2048));
    lcd_putsf(0, 6, "Place on card: %lu %%", percent);
    lcd_putsf(0, 7, "Written: %lu kB", t.written / 1024);
    lcd_putsf(0, 8, "Settings saved: %lu", t.saves);
    lcd_putsf(0, 9, "Music: %s", audio_status() & AUDIO_STATUS_PLAY ?
              "plays" : t.tracks ? "stands still" : "none found");
    lcd_putsf(0, 10, "Battery: %d %%%s", battery_level(),
              power_input_present() ? ", cable" : "");
    lcd_putsf(0, 12, "ERRORS: %lu", t.errors);
    lcd_update();
}

/* True: somebody wants to stop */
static bool wait_ticks(int ticks)
{
    long end = current_tick + ticks;

    reset_poweroff_timer();
    do
    {
        long button = button_get_w_tmo(MAX(MIN(end - current_tick, HZ/2), 1));
        if (button == BUTTON_NONE || (button & (BUTTON_REL | BUTTON_REPEAT)))
            continue;
        if (IS_SYSEVENT(button))
        {
            /* A PC that gets the card ("usb console" is off) ends the test */
            const bool stop = button == SYS_USB_CONNECTED || button == SYS_POWEROFF;
            if (stop)
                strcpy(t.stop, button == SYS_POWEROFF ? "switched off" :
                                                        "a PC has the card");
            default_event_handler(button);
            if (stop)
                return true;
            continue;
        }
        strcpy(t.stop, "button pressed");
        return true;
    }
    while (TIME_BEFORE(current_tick, end));
    return false;
}

/** The steps **/

static bool read_region(sector_t start, int count, uint32_t *sum)
{
    *sum = 0xffffffff;
    for (int at = 0; at < count; at += PIECE)
    {
        int n = MIN(PIECE, count - at);
        if (storage_read_sectors(IF_MD(0,) start + at, n, buffer) < 0)
        {
            failed("reading", start + at);
            return false;
        }
        *sum = crc_32(buffer, n * 512, *sum);
    }
    return true;
}

/* The whole card, one region after the other, each twice. Another thread can
 * write in between, so a difference has to be there again. */
static void step_read(void)
{
    uint32_t one, two;
    int count = MIN((sector_t)REGION, t.total - t.next);

    for (int i = 0; i < 2; i++)
    {
        if (!read_region(t.next, count, &one) ||
            !read_region(t.next, count, &two))
            break;
        if (one == two)
            break;
        failed(i ? "two readings differ again" : "two readings differ", t.next);
    }
    t.regions++;
    t.next += count;
    if (t.next >= t.total)
    {
        ramlog_puts("self test: the whole card is read");
        t.next = 0;
    }
}

static void fill(uint32_t seed)
{
    for (unsigned int i = 0; i < sizeof (buffer) / 4; i++)
        ((uint32_t *)buffer)[i] = seed = seed * 1664525 + 1013904223;
}

static void step_write(void)
{
    const uint32_t seed = t.steps * 7919 + 1;
    int pieces = 1 + rnd(4), size = 512 + rnd(sizeof (buffer) - 512);
    bool good = true;

    if (!sdguard_on() || t.written >= WRITE_LIMIT)
        return;
    int fd = open(TEST_FILE, O_WRONLY|O_CREAT|O_TRUNC, 0666);
    if (fd < 0)
    {
        failed("making a file", 0);
        return;
    }
    for (int i = 0; i < pieces && good; i++)
    {
        fill(seed + i);
        good = write(fd, buffer, size) == size;
        t.written += size;
    }
    good = close(fd) == 0 && good;
    if (!good)
        failed("writing", size);

    fd = good ? open(TEST_FILE, O_RDONLY) : -1;
    for (int i = 0; i < pieces && fd >= 0; i++)
    {
        uint32_t is, was;
        fill(seed + i);
        was = crc_32(buffer, size, 0xffffffff);
        if (read(fd, buffer, size) != size)
        {
            failed("reading back", i);
            break;
        }
        is = crc_32(buffer, size, 0xffffffff);
        if (is != was)
            failed("what was written is different", i);
    }
    if (fd >= 0)
        close(fd);
    if (remove(TEST_FILE) < 0)
        failed("removing", 0);
}

static void step_settings(void)
{
    if (t.saves >= SAVE_LIMIT || !sdguard_on())
        return;
    status_save(true);
    call_storage_idle_notifys(true);
    t.saves++;
}

static bool step_light(void)
{
    backlight_off();
    bool stop = wait_ticks(HZ + rnd(HZ*6));
    backlight_on();
    return stop;
}

static bool step_redraw(void)
{
    for (int n = 0; n < 15; n++)
    {
        lcd_clear_display();
        for (int i = 0; i < 12; i++)
            lcd_putsf(0, i, "%c line %d of picture %d", i == n % 12 ? '>' : ' ',
                      i, n);
        lcd_update();
        if (wait_ticks(HZ/10))
            return true;
    }
    return false;
}

/** Music **/

static void find_music(const char *path, int depth, int *folders)
{
    char name[MAX_PATH];
    DIR *dir = opendir(*path ? path : "/");

    if (!dir)
        return;
    for (struct dirent *e;
         t.tracks < TRACKS && *folders < FOLDERS && (e = readdir(dir)); )
    {
        if (e->d_name[0] == '.')
            continue;
        if (snprintf(name, sizeof (name), "%s/%s", path, e->d_name) >=
            (int)sizeof (name))
            continue;
        if (dir_get_info(dir, e).attribute & ATTR_DIRECTORY)
        {
            ++*folders;
            if (depth > 0)
                find_music(name, depth - 1, folders);
        }
        else if ((filetype_get_attr(e->d_name) & FILE_ATTR_MASK) ==
                 FILE_ATTR_AUDIO &&
                 playlist_insert_track(NULL, name, PLAYLIST_INSERT_LAST, false,
                                       false) >= 0)
            t.tracks++;
    }
    closedir(dir);
}

static void start_music(void)
{
    int folders = 0;

    if (playlist_create(NULL, NULL) < 0)
        return;
    find_music("", 3, &folders);
    if (t.tracks)
        playlist_start(0, 0, 0);
}

/** All of it **/

static const char *why_stop(void)
{
    int level = battery_level();

    if (level >= 0 && level < LOW_BATTERY && !power_input_present())
        return "battery is low";
    if (level >= 0 && level < LOW_WITH_CABLE)
        return "battery low, with a cable";
    return NULL;
}

/* True: stop */
static bool one_step(void)
{
    static const struct { const char *name, *event; } steps[] =
    {
        { "reads the card", "st: read" }, { "writes a file", "st:write" },
        { "saves settings", "st: save" }, { "light off", "st:light" },
        { "draws menus", "st: draw" }, { "waits", "st: wait" },
        { "next track", "st: next" }
    };
    static const uint8_t often[] = { 0,0,0,0,0,0,0,0, 1,1,1, 2, 3, 4,4, 5,5, 6 };
    const int step = often[rnd(ARRAYLEN(often))];
    bool stop = false;

    t.steps++;
    t.doing = steps[step].name;
    box_text(steps[step].event);
    draw();

    switch (step)
    {
    case 0: step_read(); break;
    case 1: step_write(); break;
    case 2: step_settings(); break;
    case 3: stop = step_light(); break;
    case 4: stop = step_redraw(); break;
    case 5: stop = wait_ticks(HZ + rnd(HZ*5)); break;
    case 6:
        if (audio_status() & AUDIO_STATUS_PLAY)
            audio_next();
        break;
    }
    return stop || wait_ticks(HZ/20);
}

void box_selftest(void)
{
    const int volume = global_status.volume, repeat = global_settings.repeat_mode;
    struct storage_info info;

    memset(&t, 0, sizeof (t));
    storage_get_info(0, &info);
    t.total = info.num_sectors;
    t.random = (mktime(get_time()) ^ (current_tick << 8)) | 1;
    t.doing = "looks for music";
    ramlog_printf("self test: starts, seed %lx, card %lu MB",
                  (unsigned long)t.random, (unsigned long)(t.total / 2048));
    draw();
    if (sdguard_on() && !dir_exists(TEST_DIR))
    {
        mkdir(TEST_DIR);
    }

    global_status.volume = MIN(volume, MAX(sound_min(SOUND_VOLUME), -50));
    setvol();
    global_settings.repeat_mode = REPEAT_ALL;
    start_music();

    bool stop = false;
    while (!stop)
    {
        const char *why = why_stop();
        if (why)
        {
            strlcpy(t.stop, why, sizeof (t.stop));
            break;
        }
        stop = one_step();
        if (t.steps % STEPS_IN_ROUND == 0)
        {
            t.rounds++;
            ramlog_printf("self test: round %lu, errors %lu, battery %d",
                          t.rounds, t.errors, battery_level());
        }
    }

    audio_stop();
    global_status.volume = volume;
    setvol();
    global_settings.repeat_mode = repeat;
    ramlog_printf("self test: ends, %s, %lu steps, errors %lu", t.stop, t.steps,
                  t.errors);
    t.doing = t.stop;
    backlight_on();
    draw();
    button_clear_queue();
    /* Until a button is pressed. A cable, an empty battery and the power off
     * after some time without use work here too. */
    while (1)
    {
        const long button = button_get(true);
        if (!(button & SYS_EVENT))
        {
            if (!(button & BUTTON_REL))
                return;
            continue;
        }
        default_event_handler(button);
        if (button == SYS_POWEROFF || button == SYS_USB_CONNECTED)
            return;
    }
}
