/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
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

/* void gpsp_blit(void *dst, const void *src, const uint32_t *table)
 * One line of 240 pixels, RGB565 to 24 bit. table: 256 words for the low byte
 * of a pixel and 256 for the high byte. Eight pixels are six words, stored at
 * once: the screen's memory isn't cached and takes a burst as fast as a byte.
 */

/* Two pixels of the word in \w to \p and \q */
.macro two w, p, q
    uxtb    r12, \w
    uxtb    lr, \w, ror #8
    ldr     \p, [r2, r12, lsl #2]
    uxtb    r12, \w, ror #16
    ldr     lr, [r3, lr, lsl #2]
    mov     \w, \w, lsr #24
    ldr     \q, [r2, r12, lsl #2]
    ldr     \w, [r3, \w, lsl #2]
    orr     \p, \p, lr
    orr     \q, \q, \w
.endm

    .syntax unified
    .arm
    .section .text.gpsp_blit, "ax", %progbits
    .align  2
    .global gpsp_blit
    .type   gpsp_blit, %function
gpsp_blit:
    stmfd   sp!, {r4-r11, lr}
    add     r3, r2, #1024
    add     r12, r1, #480
    str     r12, [sp, #-4]!
1:
    pld     [r1, #64]
    ldr     r8, [r1], #4
    ldr     r9, [r1], #4
    two     r8, r4, r5
    two     r9, r6, r7
    orr     r4, r4, r5, lsl #24
    mov     r5, r5, lsr #8
    orr     r5, r5, r6, lsl #16
    mov     r6, r6, lsr #16
    orr     r6, r6, r7, lsl #8
    ldr     r10, [r1], #4
    ldr     r11, [r1], #4
    two     r10, r7, r8
    two     r11, r9, r10
    orr     r7, r7, r8, lsl #24
    mov     r8, r8, lsr #8
    orr     r8, r8, r9, lsl #16
    mov     r9, r9, lsr #16
    orr     r9, r9, r10, lsl #8
    ldr     r12, [sp]
    stmia   r0!, {r4-r9}
    cmp     r1, r12
    blo     1b
    add     sp, sp, #4
    ldmfd   sp!, {r4-r11, pc}
    .size   gpsp_blit, .-gpsp_blit
