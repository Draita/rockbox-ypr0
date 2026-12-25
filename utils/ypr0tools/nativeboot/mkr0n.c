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
/* Host program: checks the header of a native image and adds the CRC that
 * nativeboot wants to see.  mkr0n <in.bin> <out.r0n> */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "r0native.h"
#include "../../../firmware/target/arm/imx37/ypr0n/loader-info.h"

static unsigned get32(const unsigned char *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24;
}

static void put32(unsigned char *p, unsigned v)
{
    for (int i = 0; i < 4; i++)
        p[i] = v >> 8 * i;
}

int main(int argc, char **argv)
{
    static unsigned char buf[R0N_IMAGE_MAX + 9];
    const char *bad = 0;
    unsigned crc = ~0u;
    size_t len;
    FILE *f;

    if (argc != 3)
    {
        fprintf(stderr, "usage: mkr0n <in.bin> <out.r0n>\n");
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f)
    {
        perror(argv[1]);
        return 1;
    }
    len = fread(buf, 1, sizeof buf, f);
    fclose(f);
    if (len < 32 || len > R0N_IMAGE_MAX)
        bad = "size must be 32 bytes to 4 MB";
    else if (get32(buf + IMAGE_MAGIC_OFFSET) != IMAGE_MAGIC)
        bad = "no \"R0NI\" at offset 4";
    else if (get32(buf + IMAGE_MAGIC_OFFSET + 4) != R0N_IMAGE_ADDR)
        bad = "wrong load address in the header";
    else if (get32(buf + IMAGE_MAGIC_OFFSET + 8) != len)
        bad = "the size in the header isn't the size of the file";
    else if (get32(buf + IMAGE_MAGIC_OFFSET + 16) != LOADER_INFO_VERSION)
        bad = "built for another LOADER_INFO_VERSION, build it again";
    if (bad)
    {
        fprintf(stderr, "%s: %s\n", argv[1], bad);
        return 1;
    }
    for (size_t i = 0; i < len; i++)
    {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++)
            crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
    }
    put32(buf + len, IMAGE_TRAILER_MAGIC);
    put32(buf + len + 4, ~crc);
    f = fopen(argv[2], "wb");
    if (!f || fwrite(buf, 1, len + 8, f) != len + 8 || fclose(f))
    {
        perror(argv[2]);
        remove(argv[2]);
        return 1;
    }
    return 0;
}
