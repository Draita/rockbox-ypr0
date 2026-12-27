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
/* What can be switched on and off for a search on the player, without another
 * build: /.rocknative/debug/debug.txt, lines of "name = on" or "name = off". The
 * values of the last start count until the card is read; those are in RAM. If
 * they are not there, or the file is missing or damaged: the defaults. None of
 * them switches a protection off. */

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "config.h"
#include "file.h"
#include "kernel.h"
#include "blackbox-internal.h"
#include "ramlog.h"

#define SWITCH_FILE "/.rocknative/debug/debug.txt"

/* As the normal build with the same options, but those of SW_RISKY are always off:
 * a build that stops the CPU when idle froze on a player. */
#define SW_IDLE     (1u << SW_IDLE_WFI | 1u << SW_IDLE_PLAIN)
#ifdef YPR0N_DEEPSLEEP
#define DEEP_DEFAULT (1u << SW_DEEP_SLEEP)
#else
#define DEEP_DEFAULT 0
#endif
/* Names: box_switch_name() */
#define DEFAULTS    (1u << SW_MEMORY_CHECK | 1u << SW_FAST_EVENTS | \
                     1u << SW_SD_DETAIL | 1u << SW_USB_CONSOLE | \
                     DEEP_DEFAULT)

struct kept { uint32_t magic, values, check; };
#define KEPT        ((volatile struct kept *)BOX_AT(BOX_SWITCHES))
#define KEPT_MAGIC  0x57534f42      /* "BOSW" in memory */
#define KEPT_CHECK(v) (~(v) ^ KEPT_MAGIC)

static uint32_t values;
static struct mutex one;        /* debug.txt: the menu, or the USB console */

bool box_on(enum box_switch s)
{
    return values >> s & 1;
}

uint32_t box_switch_values(void)
{
    return values;
}

static bool drop_idle, dropped;

static uint32_t with(uint32_t v, enum box_switch s, bool on)
{
    if (on && (SW_RISKY >> s & 1))
        v &= ~SW_RISKY;
    return (v & ~(1u << s)) | (uint32_t)on << s;
}

static void use(uint32_t v, const char *from)
{
    char line[280];
    int len = 0;

    values = v;
    box_new_switches(v);
    for (int i = 0; i < SW_COUNT && len < (int)sizeof (line); i++)
        len += snprintf(line + len, sizeof (line) - len, "%s %s %s",
                        i ? "," : "", box_switch_name(i), v >> i & 1 ? "on" : "off");
    ramlog_printf("debug: %s:%s", from, line);
}

void box_switches_start(void)
{
    uint32_t v = KEPT->values;

    mutex_init(&one);
    drop_idle = box_idle_hung();
    if (KEPT->magic == KEPT_MAGIC && KEPT->check == KEPT_CHECK(v) &&
        v < 1u << SW_COUNT && !((v & SW_RISKY) & ((v & SW_RISKY) - 1)))
        use(drop_idle ? v & ~SW_IDLE : v, "switches of the last start");
    else
        use(DEFAULTS, "default switches");
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    char *end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
        *--end = 0;
    return s;
}

/* False: that is no line of ours, so the file is damaged */
static bool read_line(char *line, uint32_t *v)
{
    line = trim(line);
    if (!*line || *line == '#')
        return true;
    char *value = strchr(line, '=');
    if (!value)
        return false;
    *value++ = 0;
    line = trim(line);
    value = trim(value);

    bool on = !strcasecmp(value, "on");
    if (!on && strcasecmp(value, "off"))
        return false;
    for (int i = 0; i < SW_COUNT; i++)
        if (!strcasecmp(line, box_switch_name(i)))
        {
            *v = with(*v, i, on);
            return true;
        }
    return false;
}

static bool write_file(uint32_t v)
{
    int fd = open(SWITCH_FILE, O_WRONLY|O_CREAT|O_TRUNC, 0666);
    bool good = fd >= 0;

    if (!good)
        return false;
    for (int i = 0; i < SW_COUNT && good; i++)
        good = fdprintf(fd, "%s = %s\n", box_switch_name(i),
                        v >> i & 1 ? "on" : "off") > 0;
    return close(fd) == 0 && good;
}

static void read_file(void)
{
    static char text[2048];
    uint32_t v = DEFAULTS;
    const char *from = "no debug.txt, default switches";
    int fd = open(SWITCH_FILE, O_RDONLY);

    if (fd >= 0)
    {
        int len = read(fd, text, sizeof (text));
        close(fd);
        bool good = len >= 0 && len < (int)sizeof (text);
        if (good && memchr(text, 0, len))
            good = false;
        if (good)
        {
            text[len] = 0;
            for (char *line = text, *next; good && line; line = next)
            {
                next = strchr(line, '\n');
                if (next)
                    *next++ = 0;
                good = read_line(line, &v);
            }
        }
        from = "switches from debug.txt";
        if (!good)
        {
            v = DEFAULTS;
            from = "debug.txt is damaged, default switches";
        }
    }

    /* Once at each start: whoever switches it on again after that gets it */
    if (drop_idle && (v & SW_IDLE))
    {
        v &= ~SW_IDLE;
        dropped = true;
        ramlog_puts("debug: IDLE STOPS CPU IS OFF AGAIN, the last session hung");
    }
    drop_idle = false;

    KEPT->magic = 0;
    KEPT->values = v;
    KEPT->check = KEPT_CHECK(v);
    KEPT->magic = KEPT_MAGIC;
    box_drain();
    use(v, from);
    memcheck_start();       /* if that was off until now */
}

void box_switches_read(void)
{
    mutex_lock(&one);
    read_file();
    mutex_unlock(&one);
}

bool box_switch_set(enum box_switch s, bool on)
{
    mutex_lock(&one);
    const uint32_t v = with(values, s, on);
    bool good = v == values;
    if (!good)
    {
        good = write_file(v);
        read_file();            /* what is there now counts */
        good = good && values == v;
    }
    mutex_unlock(&one);
    return good;
}

/* The card can't be written yet when the switches are read */
bool box_idle_dropped(void)
{
    mutex_lock(&one);
    const bool was = dropped;
    if (dropped && !write_file(values))
        ramlog_puts("debug: it is still on in debug.txt, that can't be written");
    dropped = false;
    mutex_unlock(&one);
    return was;
}
