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
/* Between nativeboot and r0native.ko */
#ifndef R0NATIVE_H
#define R0NATIVE_H

#define R0N_DEVICE  "r0native"
/* Copies the image and prepares everything. Changes nothing outside the
 * module's own memory; closing the device frees that again. */
#define R0N_LOAD    0x5230
/* Starts the image. Only returns if nothing was done. */
#define R0N_GO      0x5231

#define R0N_IMAGE_ADDR  0x40008000
#define R0N_IMAGE_MAX   0x00400000
#define R0N_LOG_MAX     1024

struct r0n_load
{
    unsigned int struct_size;   /* of this, and LOADER_INFO_VERSION: the */
    unsigned int info_version;  /* module refuses another nativeboot */
    unsigned int size;          /* bytes in image */
    unsigned int crc;           /* CRC32 of them */
    const void *image;
    const char *log;            /* first text in the RAM log */
    unsigned int log_len;
    unsigned int timeout;       /* watchdog, seconds */
    unsigned int stage, battery_mv, fb_addr, fb_stride, fb_bpp, flags;
    unsigned int pmu_version;   /* as in loader-info.h */
};

#endif /* R0NATIVE_H */
