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
#include "config.h"
#include "cpu.h"
#include "loader-info.h"

/* void native_jump(const void *image, size_t size, const void *info)
 * From the start menu to Rockbox, with IRQ and FIQ masked and the watchdog
 * running. This lies at its physical address in the menu's memory, so the MMU
 * can go off in place. The steps and their order are those of
 * utils/ypr0tools/nativeboot/handover.S. */

/* Wait until `reg` & mask is 0, or give up after a very long time */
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

    .section .text.native_jump, "ax", %progbits
    .align  5
    .global native_jump
    .type   native_jump, %function
native_jump:
    cpsid   aif, #0x13                  /* SVC mode, as MBoot */
    mov     r4, r0                      /* image */
    add     r6, r1, #3
    bic     r6, r6, #3                  /* bytes, whole words */
    mov     r7, r2                      /* hand-over data */
    mov     r0, #0

    /* L1 off, clean it */
    mrc     p15, 0, r1, c1, c0, 0
    bic     r1, r1, #0x1800             /* I cache, branch prediction */
    bic     r1, r1, #0x0004             /* D cache */
    mcr     p15, 0, r0, c7, c10, 4
    mcr     p15, 0, r1, c1, c0, 0
    mcr     p15, 0, r0, c7, c5, 4
    mcr     p15, 0, r0, c7, c14, 0      /* clean and invalidate D */
    mcr     p15, 0, r0, c7, c10, 4
    .rept   4                           /* erratum 411920 */
    mcr     p15, 0, r0, c7, c5, 0
    .endr
    .rept   11
    nop
    .endr
    mcr     p15, 0, r0, c7, c5, 6
    mcr     p15, 0, r0, c7, c10, 4
    mcr     p15, 0, r0, c7, c5, 4

    /* MMU off, this code is mapped one to one */
    ldr     r1, =0x00050078
    mcr     p15, 0, r1, c1, c0, 0
    mcr     p15, 0, r0, c7, c5, 4
    nop
    nop
    nop
    mcr     p15, 0, r0, c8, c7, 0       /* invalidate TLB */
    mcr     p15, 0, r0, c7, c10, 4
    mcr     p15, 0, r0, c7, c5, 4

    /* L2: if it is on, clean and invalidate, sync, off */
    ldr     r5, =L2CC_BASE_ADDR
    ldr     r1, [r5, #L2_CACHE_CTL_REG]
    tst     r1, #1
    beq     1f
    mov     r1, #0xff
    str     r1, [r5, #L2_CACHE_CLEAN_INV_WAY_REG]
    wait_clear r5, L2_CACHE_CLEAN_INV_WAY_REG, 0xff
    str     r0, [r5, #L2_CACHE_SYNC_REG]
    wait_clear r5, L2_CACHE_SYNC_REG, 1
    str     r0, [r5, #L2_CACHE_CTL_REG]
    mcr     p15, 0, r0, c7, c10, 4
1:
    /* No interrupt sources: TZIC, GPIO1-3, GPT */
    ldr     r5, =TZIC_BASE_ADDR + 0x180
    mvn     r1, #0
    str     r1, [r5]
    str     r1, [r5, #4]
    str     r1, [r5, #8]
    str     r1, [r5, #12]
    ldr     r5, =GPIO1_BASE_ADDR
    mov     r2, #3
1:  str     r0, [r5, #0x14]             /* IMR */
    str     r1, [r5, #0x18]             /* ISR */
    add     r5, r5, #0x4000
    subs    r2, r2, #1
    bne     1b
    ldr     r5, =GPT1_BASE_ADDR
    str     r0, [r5, #0x0c]             /* IR */
    mov     r2, #0x3f
    str     r2, [r5, #0x08]             /* SR */

    /* DMA that writes: SDMA and the card's controller, which can only be
     * touched with their clocks on: CCGR5.CG0, CG1; CCGR2.CG13, CG14, and
     * CCGR1.CG1. A display only reads. */
    ldr     r8, =CCM_BASE_ADDR
    ldr     r9, [r8, #0x9c]             /* CCGR5 */
    and     r2, r9, #0x0f
    cmp     r2, #0x0f
    bne     1f
    ldr     r5, =SDMA_BASE_ADDR
    str     r0, [r5, #0x2c]             /* INTRMASK */
    str     r1, [r5, #0x08]             /* STOP, all channels */
1:  ldr     r2, [r8, #0x90]             /* CCGR2 */
    mov     r2, r2, lsr #26
    and     r2, r2, #0x0f
    cmp     r2, #0x0f
    ldreq   r2, [r8, #0x8c]             /* CCGR1 */
    andeq   r2, r2, #0x0c
    cmpeq   r2, #0x0c
    andeq   r2, r9, #0x0c
    cmpeq   r2, #0x0c
    bne     1f
    ldr     r5, =SDHC1_BASE_ADDR
    ldr     r1, [r5, #0x2c]
    orr     r1, r1, #0x01000000         /* SYSCTL, RSTA */
    str     r1, [r5, #0x2c]
    wait_clear r5, 0x2c, 0x01000000
1:  mcr     p15, 0, r0, c7, c10, 4
    /* bursts that were on their way: a few ms */
    mov     r1, #0x20000
1:  subs    r1, r1, #1
    bne     1b

    /* The copy, and the hand-over data */
    ldr     r5, =LOADER_STATE_ADDR
    ldr     r1, =LOADER_STATE_COPY
    str     r1, [r5]
    ldr     r8, =0x40008000
    mov     r9, #0
1:  ldr     r1, [r4, r9]
    str     r1, [r8, r9]
    add     r9, r9, #4
    cmp     r9, r6
    blo     1b
    ldr     r10, =LOADER_INFO_ADDR
    mov     r9, #0
1:  ldr     r1, [r7, r9]
    str     r1, [r10, r9]
    add     r9, r9, #4
    cmp     r9, #36                     /* struct loader_info */
    blo     1b
    mcr     p15, 0, r0, c7, c10, 4

    /* Compare */
    mov     r9, #0
1:  ldr     r1, [r4, r9]
    ldr     r2, [r8, r9]
    cmp     r1, r2
    bne     failed
    add     r9, r9, #4
    cmp     r9, r6
    blo     1b

    ldr     r1, =LOADER_STATE_JUMP
    str     r1, [r5]
    mcr     p15, 0, r0, c7, c10, 4
    .rept   4
    mcr     p15, 0, r0, c7, c5, 0
    .endr
    .rept   11
    nop
    .endr
    mcr     p15, 0, r0, c7, c5, 6
    mcr     p15, 0, r0, c7, c5, 4

    /* As MBoot 0x12d8. r0 is 0. */
    ldr     r1, =0x627
    ldr     r2, =0x40000100
    mov     pc, r8

    /* Reset through the watchdog, as MBoot 0x10dfc */
failed:
    ldr     r5, =LOADER_STATE_ADDR
    ldr     r1, =LOADER_STATE_BAD
    str     r1, [r5]
    ldr     r5, =WDOG1_BASE_ADDR
    mov     r1, #0x24
    strh    r1, [r5]
1:  b       1b

    .ltorg
