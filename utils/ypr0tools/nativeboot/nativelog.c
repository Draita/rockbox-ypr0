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
/* Saves the log that a native image left in RAM, at the first Linux start
 * after it:  nativelog /mnt/media0/native-log.txt <mark>
 * The mark is the file that nativeboot wrote just before the start; the start
 * script moves it away first, so that this runs only once. Reads
 * RAM only; Linux may have used it in the meantime, so the checksum decides. */

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../../firmware/target/arm/imx37/ypr0n/loader-info.h"
#include "../../../firmware/target/arm/imx37/ypr0n/ramlog.h"

#ifndef ROOT /* for tests on a PC */
#define ROOT ""
#endif
#define MAX_LOG (256 << 10)

static unsigned char area[RAMLOG_AREA_SIZE];

static int read_area(void)
{
    int fd = open(ROOT "/dev/mem", O_RDONLY), n = 0, len = 0;

    if (fd < 0)
        return -1;
    if (lseek(fd, RAMLOG_ADDR, SEEK_SET) == RAMLOG_ADDR)
        while (len < (int)sizeof area &&
               (n = read(fd, area + len, sizeof area - len)) > 0)
            len += n;
    close(fd);
    return len == (int)sizeof area ? 0 : -1;
}

/* NULL if copy i isn't a complete log */
static const struct ramlog_head *copy_at(int i)
{
    const struct ramlog_head *head = (void *)(area + i * RAMLOG_COPY_SIZE);
    const unsigned char *text = (const void *)(head + 1);
    uint32_t sum = 5381;

    if (head->magic != RAMLOG_MAGIC || head->length > RAMLOG_TEXT_SIZE)
        return 0;
    for (uint32_t j = 0; j < head->length; j++)
        sum = sum * 33 + text[j];
    return sum == head->checksum ? head : 0;
}

static const char *loader_state(void)
{
    switch (*(const uint32_t *)(area + LOADER_STATE_ADDR - RAMLOG_ADDR))
    {
    case LOADER_STATE_LEAVE: return "hung while leaving Linux";
    case LOADER_STATE_COPY: return "stopped while copying the image";
    case LOADER_STATE_BAD:  return "stopped itself: image or hardware not as expected";
    case LOADER_STATE_JUMP: return "started the image";
    }
    return "unknown, RAM was lost or used again";
}

int main(int argc, char **argv)
{
    const struct ramlog_head *best = 0;
    char head[512], was[128];
    int fd, len, valid = 0, bad;
    struct stat st;

    if (argc != 3)
    {
        fprintf(stderr, "usage: nativelog <file> <mark>\n");
        return 2;
    }
    fd = open(argv[2], O_RDONLY);
    if (fd < 0)
        return 0;
    len = read(fd, was, sizeof was - 1);
    close(fd);
    was[len > 0 ? len : 0] = 0;
    was[strcspn(was, "\n")] = 0;

    if (read_area())
        memset(area, 0, sizeof area);
    for (int i = 0; i < RAMLOG_COPIES; i++)
    {
        const struct ramlog_head *copy = copy_at(i);

        valid += copy != 0;
        /* a reset may come between the copies: the longest is the newest */
        if (copy && (!best || copy->length > best->length))
            best = copy;
    }
    len = snprintf(head, sizeof head,
                   "\n=== last start: %s\n=== loader: %s\n=== %d of %d copies "
                   "of the log are good%s\n", was, loader_state(), valid,
                   RAMLOG_COPIES, best ? "" : ", nothing to show");

    fd = open(argv[1], O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode))
    {
        perror(argv[1]);
        return 1;
    }
    bad = (st.st_size > MAX_LOG && ftruncate(fd, 0)) ||
          write(fd, head, len) != len ||
          (best && write(fd, best + 1, best->length) != (int)best->length) ||
          fsync(fd);
    if (close(fd) || bad)
    {
        perror(argv[1]);
        return 1;
    }
    return 0;
}
