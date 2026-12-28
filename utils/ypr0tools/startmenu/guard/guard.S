/* Started by Samsung's MBoot in place of Linux on the YP-R0 (i.MX37), and
 * starts LightROM's Linux. GPL v2 or later.
 *
 * VARIANT 0 (A): only that. 1 (B): first a text for 5 seconds. 2 (C): the
 * guard, which can start a second part instead. See guard.h for the image.
 * 3 (D): as C with Power the other way round: the second part, unless Power is
 * held for HOLD_MS from the guard's start.
 *
 * MBoot jumps with interrupts, MMU and all caches off (0x10648, 0x12c0), in
 * SVC mode. No stack here, and nothing is written but `saved`, the marker, the
 * places parts are copied to, in B the panel's picture and in C the watchdog. */
#include "guard.h"

#define EPIT1_CNR   0xe3f98010      /* counts at 32768 Hz since MBoot */

    .syntax unified
    .arm
    .text
    .global guard
guard:                              @ linked at IMAGE_ADDR + GUARD_OFFSET
    adr     r0, saved               @ r0 is 0 and gets that back at the end
    stmia   r0, {r1-r14}

#if VARIANT == 1
    bl      show
    bl      wait
#elif VARIANT >= 2
    b       decide
#endif

/* Linux at the address where MBoot puts it. The source lies above the
 * destination, so going upwards never overwrites what is still to be read. */
start_linux:
    ldr     r0, =IMAGE_ADDR + LINUX_OFFSET
    ldr     r1, =IMAGE_ADDR
    ldr     r2, =IMAGE_ADDR + LINUX_SIZE
1:  ldmia   r0!, {r3-r10}
    stmia   r1!, {r3-r10}
    cmp     r1, r2
    blo     1b
    bl      sync
    adr     r0, saved
    ldmia   r0, {r1-r14}            @ r1 = machine, r2 = tags, as MBoot set them
    mov     r0, #0
    ldr     pc, =IMAGE_ADDR

/* New code was written: nothing old may be left in the write buffer, the
 * instruction cache (is off) or the prefetch buffer */
sync:
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4  @ drain the write buffer
    mcr     p15, 0, r0, c7, c5, 0   @ invalidate the instruction cache
    mcr     p15, 0, r0, c7, c5, 6   @ flush the branch target cache
    mcr     p15, 0, r0, c7, c5, 4   @ flush the prefetch buffer
    bx      lr

saved:                              @ r1-r14 as MBoot left them
    .space  14 * 4
saved_end:
    .ltorg

#if VARIANT == 1
/* MBoot draws over SPI into the panel's own memory; there is no frame buffer
 * in RAM. So send pixels the same way, with everything as MBoot left it. If
 * anything looks different, draw nothing. */
#define CCGR4       0xe3f8c098      /* clock gates; CSPI3 has bits 22-25 */
#define GPIO3_DR    0xc3f8c000      /* pin 12: panel reset, high = running */
#define CSPI3       0xe3fa8000      /* +0 receive, +4 send, +8 control, */
#define CSPI3_CTL   0x00840021      /* +c configuration, +18 status */
#define CSPI3_DIV   0x0000ff00      /* the clock dividers within control */
#define CSPI3_CFG   0x00220222
#define TEXT_TOP    170             /* between MBoot's logo and its text */

show:
    mov     r11, lr
    ldr     r0, =CCGR4
    ldr     r0, [r0]
    mvn     r0, r0
    tst     r0, #0x03c00000         @ without its clock a read may hang
    ldreq   r0, =GPIO3_DR
    ldreq   r0, [r0]
    mvneq   r0, r0
    tsteq   r0, #1 << 12
    bxne    r11
    ldr     r4, =CSPI3
    ldr     r5, [r4, #8]
    bic     r0, r5, #CSPI3_DIV
    ldr     r1, =CSPI3_CTL          @ on, 9 bits, chip select 1, not busy
    cmp     r0, r1
    ldreq   r0, [r4, #0xc]
    ldreq   r1, =CSPI3_CFG
    cmpeq   r0, r1
    bxne    r11
    ldr     r0, [r4, #0x18]
    and     r0, r0, #9              @ nothing to send, nothing received
    cmp     r0, #1
    bxne    r11

    adr     r6, window
1:  ldrh    r0, [r6], #2
    bl      send
    adr     r0, window_end
    cmp     r6, r0
    blo     1b
    adr     r6, text
2:  ldrb    r7, [r6], #1            @ 8 pixels, the left one in bit 7
    mov     r8, #8
3:  tst     r7, #0x80
    movne   r9, #0x1fc              @ data (0x100), white: 6 bits per colour
    moveq   r9, #0x100              @ black
    mov     r0, r9
    bl      send                    @ red
    mov     r0, r9
    bl      send                    @ green
    mov     r0, r9
    bl      send                    @ blue
    lsl     r7, r7, #1
    subs    r8, r8, #1
    bne     3b
    ldr     r0, =text_end
    cmp     r6, r0
    blo     2b
    bx      r11

/* One word to the panel, as MBoot 0x115dc. No answer: leave `show` */
send:
    str     r0, [r4, #4]
    orr     r0, r5, #4              @ start
    str     r0, [r4, #8]
    mov     r1, #0x10000            @ a word takes about 1.5 us
1:  subs    r1, r1, #1
    bxeq    r11
    ldr     r0, [r4, #8]
    tst     r0, #4                  @ still busy
    bne     1b
    ldr     r0, [r4]                @ a word came in for it, as always with SPI
    bx      lr

/* 5 seconds on EPIT1, which counts at 32768 Hz since MBoot's last pause
 * (0x10d7c). It is only read, and counting its steps instead of comparing
 * values works wherever it wraps. It stands still: a million reads, well under
 * a second or two. Anything else odd: 64 million reads in all. */
wait:
    ldr     r0, =EPIT1_CNR
    ldr     r1, =5 * 32768
    mov     r2, #64 << 20
    ldr     r3, [r0]
1:  mov     r4, #1 << 20
2:  subs    r2, r2, #1
    subsne  r4, r4, #1
    bxeq    lr
    ldr     r5, [r0]
    cmp     r5, r3
    beq     2b
    mov     r3, r5
    subs    r1, r1, #1
    bne     1b
    bx      lr

/* Commands to the panel (data has bit 8): columns, rows, write */
window:
    .hword  0x2a, 0x100, 0x100, 0x100, 0x100 + 239
    .hword  0x2b, 0x100, 0x100 + TEXT_TOP
    .hword  0x100, 0x100 + TEXT_TOP + TEXT_ROWS - 1, 0x2c
window_end:
    .align  2
text:
    .incbin "text.bin"              @ 240 x TEXT_ROWS, 1 bit per pixel
text_end:
    .align  2
#endif

#if VARIANT >= 2
/* Any doubt leads to `start_linux`. Up to `second` nothing is written, except that
 * a valid marker is wiped: it counts for one start. */
#define GPIO1       0xc3f84000      /* pin 26: cable or charger, high = in */
#define GPIO2       0xc3f88000      /* pin 16: Power, high = pressed */
                                    /* +0 level (as MBoot 0xf60, 0x11a14), +4 direction */
#define IOMUX       0xc3fa8000      /* per pin: its function */
#define WDOG_WCR    0xc3f98000      /* 16 bits; +2 = feed */

decide:
    ldr     r4, =MARKER_ADDR
    ldmia   r4, {r0, r5, r6, r7}    @ magic, count, step, check
    eor     r2, r0, r5
    eor     r2, r2, r6
    mvn     r2, r2
    ldr     r1, =MARKER_MAGIC
    cmp     r0, r1
    cmpeq   r2, r7
    movne   r5, #0
    movne   r6, #STEP_NONE
    moveq   r0, #0
    streq   r0, [r4]
    cmp     r6, #STEP_RECOVERY      @ recovery failed too, LightROM was chosen,
    bhs     start_linux                   @ or no step we know

    @ No cable, and Power on a pin that MBoot has set up as it always does
    ldr     r0, =IOMUX
    ldr     r1, [r0, #0xfc]         @ GPIO1_26
    and     r1, r1, #7
    cmp     r1, #3
    ldreq   r1, [r0, #0x114]        @ GPIO2_16
    andeq   r1, r1, #7
    cmpeq   r1, #4
    bne     start_linux
    ldr     r0, =GPIO1
    ldr     r1, =GPIO2
    ldr     r2, [r0, #4]            @ both inputs
    tst     r2, #1 << 26
    ldreq   r2, [r1, #4]
    tsteq   r2, #1 << 16
    ldreq   r2, [r0]
    tsteq   r2, #1 << 26            @ and no cable
    bne     start_linux

    mov     r11, #REASON_FAILED
    mov     r12, #STEP_RECOVERY
    add     r5, r5, #1
    cmp     r6, #STEP_NONE
    bne     second

    @ Power must stay down all the time, no cable may come. The time is
    @ counted as in `wait` of variant B, but a timer that stands still, or 64
    @ million reads, means Linux.
    mov     r12, #STEP_MENU
    mov     r11, #REASON_KEY
    ldr     r3, =EPIT1_CNR
    ldr     r8, =HOLD_MS * 32768 / 1000
    mov     r9, #64 << 20
    ldr     r10, [r3]
1:  mov     r7, #1 << 20
2:  subs    r9, r9, #1
    subsne  r7, r7, #1
    beq     start_linux
#if VARIANT == 2
    ldr     r2, [r1]
    tst     r2, #1 << 16
    beq     start_linux
#endif
    ldr     r2, [r0]
    tst     r2, #1 << 26
    bne     start_linux
#if VARIANT == 3
    ldr     r2, [r1]
    tst     r2, #1 << 16
    beq     second                  @ let go: the second part
#endif
    ldr     r2, [r3]
    cmp     r2, r10
    beq     2b
    mov     r10, r2
    subs    r8, r8, #1
    bne     1b
#if VARIANT == 3
    b       start_linux             @ held all the time
#endif

second:
    ldr     r0, =IMAGE_ADDR + HEADER_OFFSET
    ldmia   r0, {r1, r2}            @ magic, version
    ldr     r3, =HEADER_MAGIC
    cmp     r1, r3
    cmpeq   r2, #HEADER_VERSION
    bne     start_linux
    add     r0, r0, #0x24           @ entry of the second part
    ldmia   r0, {r0, r1, r2, r3, r10}   @ id, offset, size, address, CRC
    cmp     r0, #PART_SECOND
    cmpeq   r3, #SECOND_ADDR
    bne     start_linux
    orr     r0, r1, r2
    tst     r0, #3                  @ both whole words
    bne     start_linux
    ldr     r0, =SECOND_OFFSET
    cmp     r1, r0
    blo     start_linux
    rsbs    r0, r1, #IMAGE_MAX      @ room behind the offset
    bls     start_linux
    cmp     r2, #0
    beq     start_linux
    cmp     r2, r0
    bhi     start_linux

    add     r1, r1, #IMAGE_ADDR & 0xff000000
    add     r1, r1, #IMAGE_ADDR & 0x00ffffff
    add     r2, r2, r3              @ end
1:  ldr     r0, [r1], #4
    str     r0, [r3], #4
    cmp     r3, r2
    blo     1b

    @ CRC32 as in zlib, over the copy, half a byte at a time
    mov     r3, #SECOND_ADDR
    adr     r1, crc_table
    mvn     r0, #0
2:  ldrb    r7, [r3], #1
    eor     r0, r0, r7
    and     r7, r0, #15
    ldr     r7, [r1, r7, lsl #2]
    eor     r0, r7, r0, lsr #4
    and     r7, r0, #15
    ldr     r7, [r1, r7, lsl #2]
    eor     r0, r7, r0, lsr #4
    cmp     r3, r2
    blo     2b
    mvn     r0, r0
    cmp     r0, r10
    bne     start_linux

    @ From here on Linux can only be reached through a reset
    ldr     r0, =MARKER_MAGIC
    eor     r7, r0, r5
    eor     r7, r7, r12
    mvn     r7, r7
    mov     r1, r5
    mov     r2, r12
    mov     r3, r7
    stmia   r4, {r0-r3}
    bl      sync
    ldr     r0, =WDOG_WCR
    ldrh    r1, [r0]
    and     r1, r1, #0xff
    orr     r1, r1, #0x34           @ on (bit 2), as kernel-imx37.c
    orr     r1, r1, #(WATCHDOG_SECONDS * 2) << 8
    strh    r1, [r0]
    ldr     r1, =0x5555
    strh    r1, [r0, #2]
    ldr     r1, =0xaaaa
    strh    r1, [r0, #2]
    mov     r0, r11                 @ reason
    mov     r1, r5                  @ number of this attempt, from 1
    mov     r2, r6                  @ the step that failed
    mov     pc, #SECOND_ADDR

crc_table:
    .word   0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac
    .word   0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c
    .word   0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c
    .word   0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c
crc_end:
#endif
