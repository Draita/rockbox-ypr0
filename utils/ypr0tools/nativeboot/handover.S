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
/* From Linux to the native image. Runs at its physical address, in one 1 MB
 * section that is mapped 1:1 and not cached, with IRQ and FIQ masked and the
 * watchdog running. Position independent, uses no memory for itself: caches
 * are cleaned here, so nothing may be written before they are off.
 * r0 = physical address of the block, see handover.h. */

#include "handover.h"
#include "../../../firmware/target/arm/imx37/ypr0n/loader-info.h"

    .arch   armv6k
    .arm
    .section .rodata
    .align  5
    .global handover_start, handover_end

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

handover_start:
    mov     r4, r0
    mov     r0, #0

    /* L1 off, then clean it; same order as cpu_v6_proc_fin c00227c4 but
     * without a line that could become dirty in between */
    mrc     p15, 0, r1, c1, c0, 0
    bic     r1, r1, #0x1800             /* I cache, branch prediction */
    bic     r1, r1, #0x0004             /* D cache */
    mcr     p15, 0, r0, c7, c10, 4      /* DSB */
    mcr     p15, 0, r1, c1, c0, 0
    mcr     p15, 0, r0, c7, c5, 4       /* ISB */
    mcr     p15, 0, r0, c7, c14, 0      /* clean and invalidate D */
    mcr     p15, 0, r0, c7, c10, 4
    /* four times and 11 nops: erratum 411920, as v6_icache_inval_all */
    .rept   4
    mcr     p15, 0, r0, c7, c5, 0
    .endr
    .rept   11
    nop
    .endr
    mcr     p15, 0, r0, c7, c5, 6
    mcr     p15, 0, r0, c7, c10, 4
    mcr     p15, 0, r0, c7, c5, 4

    /* MMU off. The rest of SCTLR gets the reset value of an ARM1176, so also
     * low vectors. */
    ldr     r1, =0x00050078
    mcr     p15, 0, r1, c1, c0, 0
    mcr     p15, 0, r0, c7, c5, 4
    nop
    nop
    nop
    mcr     p15, 0, r0, c8, c7, 0       /* invalidate TLB */
    mcr     p15, 0, r0, c7, c10, 4
    mcr     p15, 0, r0, c7, c5, 4

    /* L2: clean and invalidate all ways, sync, off (l2x0_flush_all c00229d4,
     * MBoot 0x484) */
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
1:  str     r0, [r5, #0x14]             /* IMR */
    str     r1, [r5, #0x18]             /* ISR */
    add     r5, r5, #0x4000
    subs    r2, r2, #1
    bne     1b
    ldr     r5, =0xc3fa0000
    str     r0, [r5, #0x0c]             /* IR */
    mov     r2, #0x3f
    str     r2, [r5, #0x08]             /* SR */

    /* DMA. The display keeps reading its picture. */
    ldr     r6, [r4, #HO_ARGS + HO_FLAGS]
    tst     r6, #HO_SDMA_ON
    beq     1f
    ldr     r5, =0xc3fb4000
    str     r0, [r5, #0x2c]             /* INTRMASK */
    str     r1, [r5, #0x08]             /* STOP, all channels */
1:  tst     r6, #HO_ESDHC1_ON
    beq     1f
    ldr     r5, =0xc0004000
    ldr     r1, [r5, #0x2c]
    orr     r1, r1, #0x01000000         /* SYSCTL, RSTA */
    str     r1, [r5, #0x2c]
    wait_clear r5, 0x2c, 0x01000000
1:  mcr     p15, 0, r0, c7, c10, 4
    /* bursts that were on their way: a few ms */
    mov     r1, #0x20000
1:  subs    r1, r1, #1
    bne     1b

    /* The copy. Linux is gone from here on. */
    ldr     r5, =LOADER_STATE_ADDR
    ldr     r1, =LOADER_STATE_COPY
    str     r1, [r5]
    add     r6, r4, #HO_LIST
    ldr     r7, [r4, #HO_ARGS + HO_PAGES]
1:  ldmia   r6!, {r8, r9}               /* source, destination */
    mov     lr, #4096 / 32
2:  ldmia   r8!, {r0-r3, r10-r12}
    stmia   r9!, {r0-r3, r10-r12}
    ldr     r0, [r8], #4
    str     r0, [r9], #4
    subs    lr, lr, #1
    bne     2b
    subs    r7, r7, #1
    bne     1b
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4

    /* Read it back: rotating sum over all destination pages */
    add     r6, r4, #HO_LIST
    ldr     r7, [r4, #HO_ARGS + HO_PAGES]
    mov     r1, #0
1:  ldr     r9, [r6, #4]
    add     r6, r6, #8
    mov     lr, #4096 / 16
2:  ldmia   r9!, {r2, r3, r8, r10}
    add     r1, r2, r1, ror #31
    add     r1, r3, r1, ror #31
    add     r1, r8, r1, ror #31
    add     r1, r10, r1, ror #31
    subs    lr, lr, #1
    bne     2b
    subs    r7, r7, #1
    bne     1b
    ldr     r2, [r4, #HO_ARGS + HO_SUM]
    cmp     r1, r2
    bne     failed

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
    cpsid   aif, #0x13

    /* As MBoot 0x12d8. r0 is 0. */
    ldr     r1, =0x627
    ldr     r2, =0x40000100
    ldr     pc, =0x40008000

    /* Reset through the watchdog, as MBoot 0x10dfc */
failed:
    ldr     r5, =LOADER_STATE_ADDR
    ldr     r1, =LOADER_STATE_BAD
    str     r1, [r5]
    ldr     r5, =0xc3f98000
    mov     r1, #0x24
    strh    r1, [r5]
1:  b       1b

    .ltorg
handover_end:

    .section .note.GNU-stack, "", %progbits
