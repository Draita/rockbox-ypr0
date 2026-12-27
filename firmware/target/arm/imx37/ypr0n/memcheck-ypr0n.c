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
/* Has something changed memory that must stay the same? A DMA that is left
 * running, or a stack that is too small, writes where nobody looks. The code
 * and constants are compared with a copy, the free memory between the variables
 * and the RAM log with a pattern, a piece at a time when the CPU is idle. It
 * only reads, but for the pattern, and touches no hardware. */

#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "thread.h"
#include "blackbox-internal.h"
#include "ramlog.h"
#include "../../../../kernel/thread-internal.h"

extern char _loadaddress[], _rodataend[], _end[];

#define PIECE       64              /* words: a few microseconds, each */
#define PERIOD_US   1000            /* so 6 s for a round, when idle */
#define PAGE        0x1000
#define MAX_TOLD    32
#define STACK_LOW   32              /* words */

#define CODE        ((const uint32_t *)_loadaddress)
#define CODE_WORDS  ((uint32_t)(_rodataend - _loadaddress) / 4)
#define COPY        ((uint32_t *)BOX_AT(BOX_COPY))
/* Through the uncached map: the RAM itself, and nothing stays in a cache */
#define GAP_ADDR    ALIGN_UP((uint32_t)_end, 32)
#define GAP         ((uint32_t *)BOX_AT(GAP_ADDR))
#define GAP_WORDS   ((RAMLOG_ADDR - GAP_ADDR) / 4)
#define PATTERN(n)  (0x5a5a5a5a ^ (GAP_ADDR + (n) * 4))

static bool ready;
static uint32_t page_sums[(RESERVED_END - BOX_COPY) / PAGE];
static int told;

static uint32_t page_sum(const uint32_t *page)
{
    uint32_t sum = 5381;
    for (int i = 0; i < PAGE / 4; i++)
        sum = sum * 33 + page[i];
    return sum;
}

void memcheck_start(void)
{
    if (!box_mine() || !box_on(SW_MEMORY_CHECK) || ready ||
        CODE_WORDS * 4 > RESERVED_END - BOX_COPY)
        return;

    memcpy(COPY, CODE, CODE_WORDS * 4);
    for (uint32_t p = 0; p < CODE_WORDS * 4 / PAGE; p++)
        page_sums[p] = page_sum(CODE + p * (PAGE / 4));
    for (uint32_t i = 0; i < GAP_WORDS; i++)
        GAP[i] = PATTERN(i);
    ready = true;
}

static void tell(enum box_damage what, uint32_t address, uint32_t was,
                 uint32_t is)
{
    if (told++ >= MAX_TOLD)
        return;
    box_event(BOX_MEMORY, address, is);
    box_event(BOX_MEMORY_WAS, what, was);
    ramlog_printf("MEMORY CHANGED at %lx: was %08lx, now %08lx (%d)",
                  (unsigned long)address, (unsigned long)was,
                  (unsigned long)is, what);
}

static void check_code(uint32_t at, uint32_t end)
{
    for (; at < end; at++)
    {
        uint32_t is = CODE[at], was = COPY[at];
        if (is == was)
            continue;
        uint32_t page = at / (PAGE / 4);
        if (page_sum(CODE + page * (PAGE / 4)) == page_sums[page])
        {
            tell(DAMAGE_COPY, BOX_COPY + at * 4, is, was);
            COPY[at] = is;
        }
        else
        {
            tell(DAMAGE_CODE, (uint32_t)&CODE[at], was, is);
            COPY[at] = is;          /* once is enough */
            page_sums[page] = page_sum(CODE + page * (PAGE / 4));
        }
    }
}

static void check_gap(uint32_t at, uint32_t end)
{
    for (; at < end; at++)
    {
        uint32_t is = GAP[at];
        if (is == PATTERN(at))
            continue;
        tell(DAMAGE_GAP, GAP_ADDR + at * 4, PATTERN(at), is);
        GAP[at] = PATTERN(at);      /* to see if it comes again */
    }
}

/* One that is nearly full. When it runs over switch_thread() panics. */
static void check_stack(unsigned int n)
{
    static uint32_t seen;
    const struct thread_entry *t = __thread_slot_entry(n);
    int free = 0;

    if (!t || t->state == STATE_KILLED || !t->stack || !t->stack_size ||
        (seen & 1u << n))
        return;
    while (free < STACK_LOW && t->stack[free] == DEADBEEF)
        free++;
    if (free == STACK_LOW)
        return;
    seen |= 1u << n;
    tell(DAMAGE_STACK, (uint32_t)&t->stack[free], DEADBEEF, t->stack[free]);
}

/* When idle, interrupts on */
void memcheck_step(void)
{
    static uint32_t at, last;

    if (!ready || GPTCNT - last < PERIOD_US || !box_on(SW_MEMORY_CHECK))
        return;
    last = GPTCNT;

    if (at < CODE_WORDS)
        check_code(at, MIN(at + PIECE, CODE_WORDS));
    else if (at - CODE_WORDS < GAP_WORDS)
        check_gap(at - CODE_WORDS, MIN(at - CODE_WORDS + PIECE, GAP_WORDS));
    else
    {
        for (unsigned int i = 0; i < MIN(MAXTHREADS, 32); i++)
            check_stack(i);
        LIVE->memory_rounds++;
        at = 0;
        return;
    }
    at += PIECE;
    if (at > CODE_WORDS && at - PIECE < CODE_WORDS)
        at = CODE_WORDS;
}
