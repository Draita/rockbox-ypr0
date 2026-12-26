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
#ifndef LOADER_INFO_H
#define LOADER_INFO_H

/* Hand-over data from our own loader (a Linux module), at a fixed address.
 * Also included by the loader, so only plain C types here. The image runs
 * without it as well. */

#define LOADER_INFO_ADDR    0x40004000
#define LOADER_INFO_MAGIC   0x4c4e3052  /* "R0NL" in memory */
#define LOADER_INFO_VERSION 2

/* The image header, right behind the first instruction */
#define IMAGE_MAGIC_OFFSET  4
#define IMAGE_MAGIC         0x494e3052  /* "R0NI" in memory */
/* then: load address, size in bytes of the file, IMAGE_KIND_x,
 * LOADER_INFO_VERSION. The loader refuses an image with another version. */
/* Behind those `size` bytes the file on disk has 8 more: this word and the
 * CRC32 (as in zlib) of the `size` bytes. Added by nativeboot/mkr0n.c, the
 * loader refuses a file without it and doesn't copy it. */
#define IMAGE_TRAILER_MAGIC 0x434e3052  /* "R0NC" in memory */
#define IMAGE_KIND_TEST     1
#define IMAGE_KIND_ROCKBOX  2

/* The RAM log, see ramlog.h. Not at the end of RAM: a reset goes through MBoot,
 * which writes 0x43fd0000-0x43ff5233 (MBoot 0x1598, 0x15e0), and Linux hands
 * out its memory from the top down. MBoot doesn't write between 0x40408000
 * and 0x43e00000 and Linux uses this 4 MB block last. Nothing else in the
 * native image may use these 64 kB. */
#define RAMLOG_ADDR         0x40410000
#define RAMLOG_AREA_SIZE    0x10000
/* Behind the three copies: how far the loader came, for nativelog */
#define LOADER_STATE_ADDR   (RAMLOG_ADDR + 0xf000)
#define LOADER_STATE_LEAVE  0x30533052  /* "R0S0": Linux is stopped */
#define LOADER_STATE_COPY   0x31533052  /* "R0S1": before the copying */
#define LOADER_STATE_BAD    0x32533052  /* "R0S2": copy was wrong, reset */
#define LOADER_STATE_JUMP   0x33533052  /* "R0S3": image was started */

#define STAGE_HELLO         0
#define STAGE_CORE          1
#define STAGE_SCREEN        2
#define STAGE_SD            3
#define STAGE_AUDIO         4
#define STAGE_SLEEP         5
#define STAGE_ROCKBOX       6

/* flags */
#define LOADER_FLAG_WDT     (1 << 0)    /* watchdog is running */
#define LOADER_FLAG_FB      (1 << 1)    /* screen still shows fb_addr */
#define LOADER_FLAG_FB_BGR  (1 << 2)    /* first byte of a pixel is blue */

#define LOADER_PMU_KNOWN    (1 << 8)    /* in pmu_version */

#ifndef __ASSEMBLER__
struct loader_info
{
    unsigned int magic;
    unsigned int version;
    unsigned int stage;
    unsigned int battery_mv;    /* 0 = unknown */
    unsigned int fb_addr;       /* physical, 0 = none */
    unsigned int flags;
    /* The rest may be 0 for the usual 240x320, 24 bits, no padding */
    unsigned int fb_stride;     /* bytes per line */
    unsigned int fb_bpp;        /* 16, 24 or 32 */
    /* Register 0x20 of the power chip as Linux read it, with
     * LOADER_PMU_KNOWN. Without that nothing is written to the chip. */
    unsigned int pmu_version;
};

/* NULL if there is none, or it makes no sense */
const struct loader_info *loader_info_get(void);
#endif

#endif /* LOADER_INFO_H */
