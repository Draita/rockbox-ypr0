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
/* Makes an image for nativeboot out of the start menu: copies it from
 * 0x40008000 to where it belongs and starts it. The menu itself is the same,
 * byte for byte, as in the image for the start before Linux. */
#include "../../../firmware/target/arm/imx37/ypr0n/loader-info.h"

#define MENU_BASE   0x41000000

    .arch   armv6k
    .arm
    .text
    .global _start
_start:
    b       1f
    .word   IMAGE_MAGIC
    .word   0x40008000
    .word   end - _start
    .word   IMAGE_KIND_TEST
    .word   LOADER_INFO_VERSION

    /* No MMU, no caches, interrupts off; r0 to r2 stay as they are */
1:  adr     r3, menu
    ldr     r4, =MENU_BASE
    ldr     r5, =end
2:  ldr     r6, [r3], #4
    str     r6, [r4], #4
    cmp     r3, r5
    bne     2b
    mov     r6, #0
    mcr     p15, 0, r6, c7, c10, 4
    mcr     p15, 0, r6, c7, c5, 0
    mcr     p15, 0, r6, c7, c5, 4
    ldr     pc, =MENU_BASE
    .ltorg
    .align  5
menu:
    .incbin "menu.bin"
    .align  2
end:
