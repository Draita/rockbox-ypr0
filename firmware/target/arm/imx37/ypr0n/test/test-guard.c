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
/* BOX_TEST 11: what the guard lets the debug build change. Never on the player. The
 * card needs /Music/A/a.wav, /Playlists/p.m3u8 and /.rocknative/config.cfg. What each
 * call returns goes to the RAM log; guardcmp.py on the PC compares the cards. */

#include "config.h"

#if defined(BOX_TEST) && BOX_TEST == 11
#include <errno.h>
#include <stdio.h>
#include "../sd-guard-internal.h"
#include "file.h"
#include "dir.h"
#include "rbpaths.h"

#define SONG    "/Music/A/a.wav"
#define BOXES   "/.rocknative/debug"

/* Refused (false) or done (true) is what it should be */
static void expect(bool may, int rc, const char *what)
{
    ramlog_printf("guard test: %s: %s %s, %d", may == (rc >= 0) ? "good" : "WRONG",
                  what, rc >= 0 ? "done" : "refused", rc >= 0 ? 0 : errno);
}

static int make(const char *name, int flags)
{
    int fd = open(name, flags, 0666);
    if (fd < 0)
        return fd;
    int rc = write(fd, "guard", 5) == 5 ? 0 : -1;
    return close(fd) < 0 ? -1 : rc;
}

void box_test_guard(void)
{
    const int new = O_WRONLY|O_CREAT|O_TRUNC;
    unsigned long ours = 0, sum = 0;
    static uint8_t sector[SECTOR];

    expect(false, remove(SONG), "delete music");
    expect(false, rename(SONG, "/Music/A/z.wav"), "rename music");
    expect(false, rename(SONG, ROCKBOX_DIR "/a.wav"), "move music into ours");
    expect(false, rename("/Music", "/Musix"), "rename a folder");
    expect(false, make(SONG, O_WRONLY), "write music");
    expect(false, make(SONG, new), "empty music");
    expect(false, make("/new.txt", new), "file in the root");
    expect(false, mkdir("/new"), "folder in the root");
    expect(false, make("/Playlists/p.m3u8", new), "save a playlist");
    expect(false, make("/Playlists/new.m3u8", new), "new playlist");
    expect(false, remove("/Playlists/p.m3u8"), "delete a playlist");
    expect(false, make("/.rocknative/config.cfg", new), "normal settings");
    expect(false, rename("/.rocknative/config.cfg", BOXES "/c.cfg"), "move them");
    expect(false, remove("/.rocknative/rockbox.r0n"), "delete normal Rockbox");
    expect(false, mkdir("/.rocknative/new"), "folder next to ours");
    expect(false, rename(BOXES, "/.rocknative/debug2"), "rename our folder");
    expect(false, rmdir(ROCKBOX_DIR), "delete our folder");
    expect(true, make(BOXES "/t.txt", new), "file in debug");
    expect(false, rename(BOXES "/t.txt", "/Music/t.txt"), "move ours out");
    expect(true, rename(BOXES "/t.txt", ROCKBOX_DIR "/t.txt"), "move in ours");
    expect(true, remove(ROCKBOX_DIR "/t.txt"), "delete ours");
    expect(true, mkdir(BOXES "/new"), "folder in debug");
    expect(true, rmdir(BOXES "/new"), "delete it");

    /* The guard itself, without the file system: which clusters in use */
    for (uint32_t c = 2; c < sdg.l.clusters + 2; c++)
        if (get(USED, c) && sdg_classify(cluster_sector(c), 1) != REFUSED)
        {
            ours++;
            sum = sum * 31 + c;
        }
    ramlog_printf("guard test: may change %lu clusters, sum %lx", ours, sum);

    /* Last: after this the guard is off */
    storage_read_sectors(IF_MD(0,) cluster_sector(sdg.l.root), 1, sector);
    sector[0] = 0xe5;
    expect(false, sdguard_write(cluster_sector(sdg.l.root), 1, sector), "root sector");
    expect(false, make(BOXES "/t.txt", new), "anything after that");
}
#endif
