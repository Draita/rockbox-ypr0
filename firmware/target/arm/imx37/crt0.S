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

    .section .init.text,"ax",%progbits

    .global start
start:
    b       newstart
    @ Header at offset 4, see loader-info.h
    .word   IMAGE_MAGIC
    .word   _loadaddress
    .word   _imagesize
#if defined(BOOTLOADER) || defined(YPR0N_TEST_SLOT) /* see the docs, "Debug build" */
    .word   IMAGE_KIND_TEST
#else
    .word   IMAGE_KIND_ROCKBOX
#endif
    .word   LOADER_INFO_VERSION     @ the loader refuses another one

/* Entered at 0x40008000 in SVC mode with interrupts, MMU and caches off, from
 * our loader or like MBoot starts a kernel. Until the MMU is on, everything is
 * at its physical address, which is also where it is linked. */
newstart:
    msr     cpsr_c, #0xd3           @ SVC mode, no IRQ or FIQ

#if defined(BOOTLOADER) && !defined(YPR0N_MENU)
    @ Stage 0 stays without MMU and touches as little as possible
    ldr     r0, =LOADER_INFO_ADDR
    ldr     r1, [r0]
    ldr     r2, =LOADER_INFO_MAGIC
    cmp     r1, r2
    ldreq   r1, [r0, #4]
    cmpeq   r1, #LOADER_INFO_VERSION
    ldreq   r1, [r0, #8]
    cmpeq   r1, #STAGE_HELLO
    moveq   r11, #1
    movne   r11, #0
#endif

#ifdef HAVE_INIT_ATTR
    @ Copy the init code to the codec buffer, before .bss overwrites it
    ldr     r0, =_initcopy
    ldr     r1, =_initstart
    ldr     r2, =_initend
1:
    cmp     r2, r1
    ldrhi   r3, [r0], #4
    strhi   r3, [r1], #4
    bhi     1b
#endif

    @ Zero .bss and .ncbss
    ldr     r0, =_edata
    ldr     r1, =_end
    mov     r2, #0
1:
    cmp     r1, r0
    strhi   r2, [r0], #4
    bhi     1b

    @ The other modes' stacks
    msr     cpsr_c, #0xd2           @ IRQ
    ldr     sp, =irq_stack
    msr     cpsr_c, #0xd7           @ abort
    ldr     sp, =exc_stack
    msr     cpsr_c, #0xdb           @ undefined
    ldr     sp, =exc_stack
    msr     cpsr_c, #0xd3           @ SVC, only until the switch below
    ldr     sp, =exc_stack
    msr     cpsr_c, #0xdf           @ SYS, where everything runs

    ldr     sp, =stackend
    ldr     r2, =stackbegin
    ldr     r3, =0xdeadbeef
1:
    cmp     sp, r2
    strhi   r3, [r2], #4
    bhi     1b

#if defined(BOOTLOADER) && !defined(YPR0N_MENU)
    cmp     r11, #0
    blne    stage_hello             @ does not return
#endif

    @ Vectors: the low ones, address 0 is mapped to the start of RAM. The
    @ first 256 bytes there are free, then come MBoot's ATAGs.
    ldr     r0, =vectors
    ldr     r1, =VECTORS_BASE
    mov     r2, #16
1:
    ldr     r3, [r0], #4
    str     r3, [r1], #4
    subs    r2, r2, #1
    bne     1b

    bl      mmu_prepare

    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4  @ drain the write buffer
    mcr     p15, 0, r0, c7, c7, 0   @ invalidate both L1 caches
    mcr     p15, 0, r0, c8, c7, 0   @ invalidate the TLBs
    mcr     p15, 0, r0, c2, c0, 2   @ TTBCR: only TTBR0
    ldr     r1, =TTB_BASE_ADDR
    mcr     p15, 0, r1, c2, c0, 0
    mov     r1, #1                  @ domain 0: client, check permissions
    mcr     p15, 0, r1, c3, c0, 0
    mcr     p15, 0, r0, c13, c0, 0  @ FCSE off
    mcr     p15, 0, r0, c13, c0, 1  @ ASID 0
    ldr     r1, =0x80000016         @ peripheral port: 2 GB from 0x80000000,
    mcr     p15, 0, r1, c15, c2, 4  @ as MBoot sets it

    @ MMU, both caches, branch prediction, unaligned access as ARMv6 and
    @ ARMv6 page tables. Low vectors, no alignment checks.
    ldr     r1, =0x00c5187d
    mcr     p15, 0, r1, c1, c0, 0
    mcr     p15, 0, r0, c7, c5, 6   @ flush the branch target cache
    mcr     p15, 0, r0, c7, c10, 4
    mcr     p15, 0, r0, c7, c5, 4   @ flush the prefetch buffer
    nop
    nop
    nop
    nop

    bl      main
    b       system_reboot
    .ltorg

/** Exceptions **/

/* Store r0-r12, the address and sp and lr of the interrupted code, then
 * exception_handler(number, registers, spsr) */
.macro exception name, number, offset
\name:
    sub     lr, lr, #\offset
    stmfd   sp!, {r0-r12, lr}
    mov     r0, #\number
    b       exception_common
.endm

    .section .text.exceptions,"ax",%progbits
    exception exc_undef,    0, 4
    exception exc_prefetch, 1, 4

    @ An abort that take_abort() in sleep-imx37.c asked for: imprecise and
    @ external. Count it and go on. Any other is a crash.
exc_data:
    sub     lr, lr, #8
    stmfd   sp!, {r0-r2, lr}
    ldr     r0, =abort_wanted
    ldr     r1, [r0]
    cmp     r1, #0
    beq     1f
    mrc     p15, 0, r1, c5, c0, 0
    ldr     r2, =0x40f
    and     r2, r1, r2
    sub     r2, r2, #0x400
    cmp     r2, #6
    bne     1f
    str     r1, [r0, #8]            @ abort_status
    ldr     r1, [r0, #4]            @ aborts_taken
    add     r1, r1, #1
    str     r1, [r0, #4]
    mov     r1, #0                  @ one is enough
    str     r1, [r0]
    ldmfd   sp!, {r0-r2, pc}^
1:  ldmfd   sp!, {r0-r2, lr}
    stmfd   sp!, {r0-r12, lr}
    mov     r0, #2
    b       exception_common

    exception exc_swi,      4, 4

exception_common:
    sub     sp, sp, #8
    stmia   sp, {sp, lr}^           @ those of the interrupted code
    nop
    mov     r1, sp
    mrs     r2, spsr
    b       exception_handler

    @ Something called address 0. That is no exception, the mode is still the
    @ caller's, and lr says where it was.
exc_zero:
    cpsid   if
    stmfd   sp!, {r0-r12, lr}
    add     r3, sp, #14*4
    stmfd   sp!, {r3, lr}
    mov     r0, #5
    mov     r1, sp
    mrs     r2, cpsr
    b       exception_handler

    .ltorg
    .bss
    .align  2
    .global abort_wanted, aborts_taken, abort_status
abort_wanted:   .space 4
aborts_taken:   .space 4
abort_status:   .space 4

/* Copied to the start of RAM: 8 jumps and their addresses */
    .section .rodata.vectors,"a",%progbits
    .align  2
vectors:
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    ldr     pc, [pc, #24]
    subs    pc, lr, #4              @ FIQ, not used
    .word   exc_zero
    .word   exc_undef
    .word   exc_swi
    .word   exc_prefetch
    .word   exc_data
    .word   exc_swi                 @ reserved
    .word   irq_handler
    .word   0

    .section .bss.stacks,"aw",%nobits
    .align  12
    .global irq_guard, exc_guard    @ not mapped, see mmu_prepare
irq_guard:
    .space  0x1000
    .space  0x2000
irq_stack:
exc_guard:
    .space  0x1000
    .space  0x2000                  @ also draws the crash screen
exc_stack:
