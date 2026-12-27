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
/* The black box: on the card, as text. In the main thread at the start, once
 * the card may be written: /.rocknative/debug/001.txt and on, the newest 20.
 * Through the file system, so through sd-guard.c like everything else. A box is
 * only let go when the file was read back and is right. */

#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "dir.h"
#include "file.h"
#include "guarded_writes.h"
#include "blackbox-internal.h"
#include "ramlog.h"

#define BOX_DIR         "/.rocknative/debug"    /* also of a build with its own folder */
#define KEEP_FILES      20
#define LIMIT           (HZ*20)     /* for all of it, one box at each start */
#define MAX_LINES       9000        /* a quarter of that at each next try */
#define TRIES           3           /* then only at every other start */

/** Text to a file **/

static struct
{
    int fd, used;
    uint32_t size, sum;
    long since;
    bool bad;
    char text[4096];
} out;

static uint32_t sum_add(uint32_t sum, const char *text, int len)
{
    while (len-- > 0)
        sum = sum * 33 + (unsigned char)*text++;
    return sum;
}

static void flush(void)
{
    if (out.used && !out.bad)
    {
        out.sum = sum_add(out.sum, out.text, out.used);
        out.size += out.used;
        out.bad = write(out.fd, out.text, out.used) != out.used ||
                  TIME_AFTER(current_tick, out.since + LIMIT);
    }
    out.used = 0;
}

void box_put(const char *text, int len)
{
    while (len > 0)
    {
        int n = MIN(len, (int)sizeof (out.text) - out.used);
        memcpy(out.text + out.used, text, n);
        out.used += n;
        text += n;
        len -= n;
        if (out.used == sizeof (out.text))
            flush();
    }
}

/* What was written is what is on the card */
static bool read_back(const char *name)
{
    uint32_t sum = 5381, size = 0;
    int n, fd = open(name, O_RDONLY);

    if (fd < 0)
        return false;
    while ((n = read(fd, out.text, sizeof (out.text))) > 0)
    {
        if (TIME_AFTER(current_tick, out.since + LIMIT))
            break;
        sum = sum_add(sum, out.text, n);
        size += n;
    }
    close(fd);
    return n == 0 && size == out.size && sum == out.sum;
}

/** Files **/

#ifdef HAVE_GUARDED_WRITES
/* NNN.txt, or -1 */
static int file_number(const char *name)
{
    int n = 0, i = 0;
    for (; name[i] >= '0' && name[i] <= '9' && i < 6; i++)
        n = n * 10 + name[i] - '0';
    return i >= 3 && !strcasecmp(name + i, ".txt") ? n : -1;
}

/* The highest number, and the lowest. Returns how many there are. */
static int look(int *highest, int *lowest)
{
    int count = 0;
    DIR *dir = opendir(BOX_DIR);

    *highest = 0;
    *lowest = 1000000;
    if (!dir)
        return 0;
    for (struct dirent *entry; (entry = readdir(dir)); )
    {
        int n = file_number(entry->d_name);
        if (n < 0)
            continue;
        count++;
        *highest = MAX(*highest, n);
        *lowest = MIN(*lowest, n);
    }
    closedir(dir);
    return count;
}

static void file_name(char *buf, int size, int number)
{
    snprintf(buf, size, BOX_DIR "/%03d.txt", number);
}

static bool save(const struct box_bank *bank, uint32_t tries)
{
    char name[MAX_PATH];
    int highest, lowest;

    if (!dir_exists(BOX_DIR) && mkdir(BOX_DIR) < 0)
        return false;
    look(&highest, &lowest);
    file_name(name, sizeof (name), highest + 1);

    out.fd = open(name, O_WRONLY|O_CREAT|O_TRUNC, 0666);
    if (out.fd < 0)
        return false;
    out.used = 0;
    out.size = 0;
    out.sum = 5381;
    out.bad = false;
    box_report(bank, MAX_LINES >> 2 * MIN(tries, 3));
    flush();
    if (close(out.fd) < 0 || out.bad || !read_back(name))
    {
        remove(name);
        return false;
    }
    ramlog_printf("box: session %lu is in %s", (unsigned long)bank->head.session,
                  name);
    /* Only now the oldest go */
    for (int i = 0; i < KEEP_FILES &&
                    look(&highest, &lowest) > KEEP_FILES; i++)
    {
        file_name(name, sizeof (name), lowest);
        if (remove(name) < 0)
            break;
    }
    return true;
}
#endif

#ifdef YPR0N_BOX
bool box_newest(char *name, int size)
{
    int highest, lowest;
    if (!look(&highest, &lowest))
        return false;
    file_name(name, size, highest);
    return true;
}
#endif

void box_save(void)
{
#ifdef YPR0N_BOX
    if (!box_mine())
        ramlog_puts("box: no free place, this session is not recorded");
#else
    box_places_log();       /* else box_start() has done these */
    box_keep_live();
#endif

    /* Of those that were tried the least the newest one, so that one that can't
     * be saved isn't in the way of the others */
    struct box_bank *bank = NULL;
    int waiting = 0;
    for (int i = 0; i < BOX_BANK_COUNT; i++)
    {
        struct box_bank *b = box_bank(i);
        if (!b || !box_unsaved(b))
            continue;
        waiting++;
        if (!bank || b->head.tries < bank->head.tries ||
            (b->head.tries == bank->head.tries &&
             b->head.session > bank->head.session))
            bank = b;
    }
    if (!bank)
        return;
#ifdef HAVE_GUARDED_WRITES
    /* If saving is what hangs, not at every start */
    const uint32_t tries = bank->head.tries;
    out.since = current_tick;
    bank->head.tries = tries + 1;
    box_drain();
    if (tries >= TRIES && tries % 2)
        ramlog_puts("box: saving it went wrong before, at the next start");
    else if (sdguard_on())
    {
        box_text("box: save");
        if (save(bank, tries))
        {
            bank->head.end = BOX_SAVED ^ BOX_MAGIC;
            box_drain();
            box_text("box: saved");
            waiting--;
        }
    }
#endif
    if (waiting)
        ramlog_printf("box: %d not saved, kept in RAM for the next start", waiting);
}
