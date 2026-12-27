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
#ifndef NATIVE_START_H
#define NATIVE_START_H

#include <stddef.h>

/* Starts Rockbox from the SD card, for the start menu (YPR0N_MENU), whether
 * that was started from Linux or right after MBoot.
 *
 * Returns only if it can't: with the reason, in lines of at most 19
 * characters. Until then nothing has changed.
 *
 * Before: system_init(), kernel_init(), i2c_init(), power_init(), adc_init(),
 * button_init_device() and enable_irq(). Uses LOAD_BASE, LOAD_MAX bytes. */
const char *native_start(void);

/* The file system and the card, once; see native-start.c */
void native_storage_start(void);

/* native-jump.S: turns MMU, caches and DMA off, copies the image to 0x40008000
 * and the hand-over data to LOADER_INFO_ADDR, compares and jumps. It has to
 * run at its physical address, away from where the image goes. */
void native_jump(const void *image, size_t size, const void *info)
     __attribute__((noreturn));

#endif /* NATIVE_START_H */
