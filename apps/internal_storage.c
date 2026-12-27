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

/* When the internal storage opens, and what the screen says about it. The
 * drive itself is nand-ypr0n.c, what is left after a freeze crash-ypr0n.c. */

#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "pathfuncs.h"
#include "mv.h"
#include "nand.h"
#include "settings.h"
#include "splash.h"
#include "usb.h"
#include "internal_storage.h"
#include "crash-ypr0n.h"
#include "start-ypr0n.h"

/* It has no partition table, so one volume, the first of drive 1 */
#define VOLUME      NUM_VOLUMES_PER_DRIVE
#define SIGN        PATH_ROOTSTR "<"        /* "/<Internal4>/", in a playlist */
#define LONGEST_NAME 32

static bool is_there(const char *path)
{
    int vol = path_strip_volume(path, NULL, false);
    return vol >= VOLUME && vol != ROOT_VOLUME;
}

bool internal_offer(char *name)
{
    if (!global_settings.internal_storage || volume_ismounted(VOLUME))
        return false;
    get_volume_name(VOLUME, name);
    return true;
}

static bool open_it(void)
{
    if (volume_ismounted(VOLUME))
        return true;
    if (!global_settings.internal_storage)
    {
        splash(HZ*3, "Internal storage is off: Settings, General Settings, System");
        return false;
    }
    /* Resuming at the start by itself, or the screen of the last time */
    if (start_running())
    {
        splash(HZ*2, "This is on the internal storage, which only opens when "
                     "you choose it yourself");
        return false;
    }

    if (nand_state() == NAND_CLOSED)
    {
        long start = current_tick;
        int shown = -1;

        internal_mark(true);
        nand_open();
        while (nand_state() == NAND_OPENING)    /* it has a limit, 20 s */
        {
            int s = (current_tick - start) / HZ;
            if (s != shown)
                splashf(0, "Opening internal storage... %d s", shown = s);
            sleep(HZ/20);
        }
        /* The storage thread mounts it */
        for (int i = 0; i < 60 && nand_state() == NAND_OPEN &&
                        !volume_ismounted(VOLUME); i++)
            sleep(HZ/20);
        if (!volume_ismounted(VOLUME))
        {
            /* What it has is no file system, or a PC came in between and has
             * the drives: then it can be tried again */
            if (nand_take_away(!usb_inserted()))
                internal_mark(false);
        }
    }
    if (volume_ismounted(VOLUME))
        return true;
    splash(HZ*3, nand_state() == NAND_CLOSED ? "Internal storage: try again" :
                 "The internal storage can't be read. It stays closed until "
                 "the next start");
    return false;
}

bool internal_refuses(const char *path)
{
    if (!is_there(path))
        return false;
    splash(HZ*3, "The internal storage can only be read, not changed");
    return true;
}

bool internal_open(const char *path)
{
    return !is_there(path) || open_it();
}

/* Does the file name something on it? By the number: the word before that may
 * be another one, in a list that was made elsewhere. */
static bool names_it(const char *file)
{
    char buf[512 + 1];
    int have = 0, n;
    bool found = false;

    int fd = open(file, O_RDONLY);
    if (fd < 0)
        return false;
    while (!found && (n = read(fd, buf + have, sizeof (buf) - 1 - have)) > 0)
    {
        have += n;
        buf[have] = '\0';
        for (const char *p = buf; !found && (p = strstr(p, SIGN)); p++)
            found = is_there(p);
        /* it can be cut in two */
        int left = MIN(have, LONGEST_NAME);
        memmove(buf, buf + have - left, left);
        have = left;
    }
    close(fd);
    return found;
}

bool internal_missing(const char *file)
{
    return !volume_ismounted(VOLUME) && (is_there(file) || names_it(file));
}

bool internal_open_list(const char *file)
{
    return !internal_missing(file) || open_it();
}

void internal_set(bool on)
{
    static bool was = true;

    if (was && !on && nand_state() == NAND_OPEN && nand_take_away(false))
        internal_mark(false);
    was = on;
}

void internal_sleep(bool sleeps)
{
    if (nand_state() == NAND_OPEN)
        internal_mark(!sleeps);
}

void internal_tell(void)
{
    if (internal_turned_off())
        splash(HZ*6, "The player stopped while the internal storage was open. "
                     "It is off now: Settings, General Settings, System");
}
