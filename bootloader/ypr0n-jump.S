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
/* Leaves the start menu for a program in memory:
 *     menu_jump(source, bytes, target)
 * Same order as utils/ypr0tools/nativeboot/handover.S, from which most of this
 * comes. All code here lies at its physical address, so the MMU can go off in
 * place. Does not return. */
#include "config.h"
#include "cpu.h"
#include "loader-info.h"

    .macro  wait_clear base, offset, mask
    mov     r2, #0x1000000
.Lwait\@:
    ldr     r1, [\base, #\offset]
    tst     r1, #\mask
    beq     .Ldone\@
    subs    r2, r2, #1
    bne     .Lwait\@
    b       failed
.Ldone\@:
    .endm

    .section .text.menu_jump,"ax",%progbits
    .align  5
    .global menu_jump
menu_jump:
    mov     r8, r0
    add     r9, r1, #3
    bic     r9, r9, #3
    mov     r10, r2
    mov     r0, #0
    cpsid   aif

    /* L1 off, then clean it */
    mrc     p15, 0, r1, c1, c0, 0
    bic     r1, r1, #0x1800
    bic     r1, r1, #0x0004
    mcr     p15, 0, r0, c7, c10, 4
    mcr     p15, 0, r1, c1, c0, 0
    mcr     p15, 0, r0, c7, c5, 4
    mcr     p15, 0, r0, c7, c14, 0
    mcr     p15, 0, r0, c7, c10, 4
    .rept   4
    mcr     p15, 0, r0, c7, c5, 0
    .endr
    .rept   11
    nop
    .endr
    mcr     p15, 0, r0, c7, c5, 6
    mcr     p15, 0, r0, c7, c10, 4
    mcr     p15, 0, r0, c7, c5, 4

    /* MMU off */
    ldr     r1, =0x00050078
    mcr     p15, 0, r1, c1, c0, 0
    mcr     p15, 0, r0, c7, c5, 4
    nop
    nop
    nop
    mcr     p15, 0, r0, c8, c7, 0
    mcr     p15, 0, r0, c7, c10, 4
    mcr     p15, 0, r0, c7, c5, 4

    /* L2: clean and invalidate all ways, sync, off */
    mov     r5, #0xb0000000
    mov     r1, #0xff
    str     r1, [r5, #0x7fc]
    wait_clear r5, 0x7fc, 0xff
    str     r0, [r5, #0x730]
    wait_clear r5, 0x730, 1
    str     r0, [r5, #0x100]
    mcr     p15, 0, r0, c7, c10, 4

    /* No interrupt sources: TZIC, then GPIO1-3 and GPT */
    ldr     r5, =0xb0800180
    mvn     r1, #0
    str     r1, [r5]
    str     r1, [r5, #4]
    str     r1, [r5, #8]
    str     r1, [r5, #12]
    ldr     r5, =0xc3f84000
    mov     r2, #3
1:  str     r0, [r5, #0x14]
    str     r1, [r5, #0x18]
    add     r5, r5, #0x4000
    subs    r2, r2, #1
    bne     1b
    ldr     r5, =0xc3fa0000
    str     r0, [r5, #0x0c]
    mov     r2, #0x3f
    str     r2, [r5, #0x08]

    /* The card's controller. It has a clock: the file came through it. */
    ldr     r5, =0xc0004000
    ldr     r1, [r5, #0x2c]
    orr     r1, r1, #0x01000000
    str     r1, [r5, #0x2c]
    wait_clear r5, 0x2c, 0x01000000

    /* Copy, then compare */
    mov     r4, #0
1:  ldr     r1, [r8, r4]
    str     r1, [r10, r4]
    add     r4, r4, #4
    cmp     r4, r9
    blo     1b
    mcr     p15, 0, r0, c7, c10, 4
    mov     r4, #0
1:  ldr     r1, [r8, r4]
    ldr     r2, [r10, r4]
    cmp     r1, r2
    bne     failed
    add     r4, r4, #4
    cmp     r4, r9
    blo     1b

    /* The panel no longer shows Linux's picture: the program has to set up the
     * screen by itself */
    ldr     r5, =LOADER_INFO_ADDR
    mov     r1, #STAGE_ROCKBOX
    str     r1, [r5, #0x08]
    str     r0, [r5, #0x10]
    ldr     r1, [r5, #0x14]
    bic     r1, r1, #LOADER_FLAG_FB
    str     r1, [r5, #0x14]
    mcr     p15, 0, r0, c7, c10, 4

    .rept   4
    mcr     p15, 0, r0, c7, c5, 0
    .endr
    .rept   11
    nop
    .endr
    mcr     p15, 0, r0, c7, c5, 6
    mcr     p15, 0, r0, c7, c5, 4
    cpsid   aif, #0x13

    /* As MBoot 0x12d8. r0 is 0. */
    ldr     r1, =0x627
    ldr     r2, =0x40000100
    bx      r10

failed:
    ldr     r5, =0xc3f98000
    mov     r1, #0x24
    strh    r1, [r5]
1:  b       1b
    .ltorg
