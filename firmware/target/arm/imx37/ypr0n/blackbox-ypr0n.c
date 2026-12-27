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
/* The black box: records. No locks, no memory, no waiting. What it writes goes
 * straight to the RAM (strongly ordered, then the write buffer is drained), so
 * an access that never ends is still the last thing that is in it. */

#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "thread.h"
#include "blackbox-internal.h"
#include "ramlog.h"
#include "start-ypr0n.h"
#include "../../../../kernel/thread-internal.h"

#define FAST_PER_TICK   40          /* so the list has half a second or more */
#define FREEZE_US       500000      /* main thread stands still: keep the list */
#define STUCK_TICKS     (HZ*8)
#define NO_WATCHDOG_TICKS (HZ*60)   /* it runs, but nobody feeds */

static struct box_bank *mine;
static uint32_t counts[LISTS];
static const uint16_t sizes[LISTS] =
    { FAST_EVENTS, RARE_EVENTS, SD_EVENTS, DATA_EVENTS };
static struct box_event *starts[LISTS];
static uint32_t now_running;        /* slot */
static bool is_idle, slept, fast_frozen;
static int fast_left;
static uint32_t left_out;

static unsigned int main_id;
static uint32_t main_seen;          /* us */
static long main_tick, fed_tick;    /* ticks: it ran, it did something */
static long switch_tick;            /* any thread gave up the CPU */
static bool main_waits;             /* for a button, that isn't stuck */
static bool stuck;
static long stuck_since;

/** Lists **/

static inline int irq_off(void)
{
    int cpsr;
    asm volatile ("mrs %0, cpsr \n cpsid i" : "=r"(cpsr) : : "memory");
    return cpsr;
}

static inline void irq_back(int cpsr)
{
    asm volatile ("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
}

/* All in one burst: it is there completely or not at all */
static void store(volatile void *to, uint32_t w0, uint32_t w1, uint32_t w2,
                  uint32_t w3)
{
    register uint32_t r2 asm("r2") = w0, r3 asm("r3") = w1, r4 asm("r4") = w2,
                      r5 asm("r5") = w3;
    asm volatile ("stmia %0, {r2-r5}" : :
                  "r"(to), "r"(r2), "r"(r3), "r"(r4), "r"(r5) : "memory");
    box_drain();
}

static int list_of(enum box_kind kind)
{
    switch (kind)
    {
    case BOX_GATE: case BOX_SWITCH: case BOX_IRQ: case BOX_MORE:
        return LIST_FAST;
    case BOX_SD: case BOX_SYSCTL:
        return LIST_SD;
    case BOX_DATA:
        return LIST_DATA;
    default:
        return LIST_RARE;
    }
}

/* Where an operation is, to add how it ended: 0 or list + 1 << 16 | number */
uint32_t box_event(enum box_kind kind, uint32_t a, uint32_t b)
{
    if (!mine)
        return 0;

    int list = list_of(kind);
    int cpsr = irq_off();

    if (list == LIST_FAST)
    {
        if (fast_frozen || fast_left <= 0 || !box_on(SW_FAST_EVENTS))
        {
            left_out++;
            irq_back(cpsr);
            return 0;
        }
        fast_left--;
    }

    uint32_t number = counts[list]++ & 0xffff;
    uint32_t who = now_running | ((cpsr & 0x1f) == 0x12 ? BOX_IN_IRQ : 0) |
                   (cpsr & 0x80 ? BOX_NO_IRQ : 0);
    store(&starts[list][number & (sizes[list] - 1)], GPTCNT,
          kind | who << 8 | number << 16, a, b);
    irq_back(cpsr);
    return (list + 1) << 16 | number;
}

/* NULL: it was overwritten */
static volatile struct box_event *find(uint32_t event)
{
    if (!mine || !event)
        return NULL;
    int list = (event >> 16) - 1;
    uint16_t number = event;
    if ((uint16_t)(counts[list] - number) > sizes[list])
        return NULL;
    return &starts[list][number & (sizes[list] - 1)];
}

void box_text(const char *text)
{
    do
    {
        uint32_t part[2] = { 0, 0 };
        for (int i = 0; i < 8 && *text; i++)
            ((char *)part)[i] = *text++;
        box_event(BOX_TEXT, part[0], part[1]);
    }
    while (*text);
}

static uint32_t result(int rc, uint32_t since)
{
    uint32_t us = GPTCNT - since;
    uint32_t time = us < 0x800 * 16 ? us / 16 : 0x800 | MIN(us / 1000, 0x7ff);
    return (rc >= 0 ? 1 : MIN(1 - rc, 15)) << 28 | time << 16;
}

/** I2C **/

uint32_t box_i2c(int addr, const uint8_t *out, int nout, int nin)
{
    return box_event(BOX_I2C, addr | MIN(nout, 3) << 7 | MIN(nin, 127) << 9,
                     (nout > 0 ? out[0] : 0) | (nout > 1 ? out[1] << 8 : 0));
}

void box_i2c_end(uint32_t event, int rc, int first)
{
    volatile struct box_event *e = find(event);
    if (!e)
        return;
    if (first >= 0 && rc >= 0)
        e->b = (e->b & 0xffff) | first << 16 | 1 << 24;
    e->a = (e->a & 0xffff) | result(rc, e->time);
}

/** The card: one command at a time, under the host's lock **/

static uint32_t sd_event, sd_a, sd_time, data_event, data_a;

void box_sd(int command, int blocks, bool write, uint32_t argument)
{
    sd_a = command | MIN(blocks, 255) << 6 | write << 14 | slept << 15;
    slept = false;
    sd_time = GPTCNT;
    sd_event = box_event(BOX_SD, sd_a, argument);
}

void box_sd_step(enum box_sd_step step)
{
    volatile struct box_event *e = find(sd_event);
    if (!e)
        return;
    e->a = sd_a | step << 16;
    box_drain();
}

void box_sd_end(int rc)
{
    volatile struct box_event *e = find(sd_event);
    if (e)
        e->a = sd_a | result(rc, sd_time);
    sd_event = 0;
}

/* a: words done, IRQSTAT without its empty bits, 14 = write, 15 = done */
void box_data(uint32_t words, bool write, uint32_t irqstat, uint32_t prsstat)
{
    uint32_t irq = (irqstat & 0x3f) | (irqstat >> 16 & 0x7f) << 6 |
                   (irqstat >> 28 & 1) << 13;
    data_a = (words & 0xffff) | (irq | write << 14) << 16;
    data_event = box_event(BOX_DATA, data_a, prsstat);
}

void box_data_done(void)
{
    volatile struct box_event *e = find(data_event);
    if (e)
        e->a = data_a | 1u << 31;
}

/** Kernel **/

void box_irq(int irq, bool begins)
{
    static int last = -1;
    static uint32_t often;
    extern char irq_guard[];

    if (!mine)
        return;
    LIVE->irq = begins ? irq | 0x100 : irq;
    if (!begins)
        return;
    often++;
    if (irq == last)
        return;
    /* irq_handler() saves the address first, and interrupts don't nest */
    box_event(BOX_IRQ, irq | MIN(often, 0xffffff) << 8,
              *(uint32_t *)(irq_guard + 0x3000 - 4));
    last = irq;
    often = 0;
}

/* From the scheduler, interrupts off */
void box_switch(const struct thread_entry *to)
{
    uint32_t slot = THREAD_ID_SLOT(to->id);

    if (!mine)
        return;
    switch_tick = current_tick;
    if (slot != now_running || is_idle)
    {
        LIVE->thread = slot;
        if (slot != now_running)
            box_event(BOX_SWITCH, slot | now_running << 8, to->context.lr);
        now_running = slot;
        is_idle = false;
    }
    if (to->id == main_id)
    {
        main_seen = GPTCNT;
        main_tick = current_tick;
        main_waits = fast_frozen = false;
    }
}

/* As both versions of core_sleep() in system-arm-classic.h, interrupts off */
void box_idle(void)
{
    if (mine && !is_idle)
    {
        is_idle = true;
        LIVE->thread = now_running | 0x100;
    }
    if (box_on(SW_IDLE_WFI))
    {
        if (mine)
            LIVE->wfi = 1;
        slept = true;
        asm volatile ("mcr p15, 0, %0, c7, c10, 4 \n"
                      "mcr p15, 0, %0, c7, c0, 4 \n" : : "r"(0));
        if (mine)
            LIVE->wfi = 0;
        enable_irq();
    }
    else
    {
        enable_irq();
        asm volatile ("nop\n nop\n nop\n nop\n");
    }
    memcheck_step();
}

void box_main_is(unsigned int id)
{
    main_id = id;
    main_seen = GPTCNT;
    main_tick = fed_tick = current_tick;
}

void box_progress(void)
{
    fed_tick = main_tick = current_tick;
    main_seen = GPTCNT;
}

void box_main_waits(void)
{
    main_waits = true;
}

void box_clock(uint32_t seconds)
{
    if (!mine)
        return;
    LIVE->clock_time = GPTCNT;
    LIVE->clock = seconds;
}

/* The last events in the RAM log as well: that is all that LightROM's side saves */
static void take_tail(void)
{
    static char text[RAMLOG_TAIL_SIZE];
    static const uint8_t lists[] = { LIST_RARE, LIST_SD, LIST_DATA, LIST_FAST };
    static const uint8_t want[] = { 14, 10, 3, 6 };
    int len = snprintf(text, sizeof (text),
                       "box: %lu s, tick at %lx, irq off at %lx, irq %lx, "
                       "thread %lx\n", (unsigned long)(current_tick / HZ),
                       (unsigned long)LIVE->tick_pc,
                       (unsigned long)LIVE->irqs_off - 8,
                       (unsigned long)LIVE->irq, (unsigned long)LIVE->thread);

    for (unsigned int l = 0; l < ARRAYLEN(lists); l++)
        for (int n = MIN(want[l], counts[lists[l]]); n > 0; n--)
        {
            uint32_t number = counts[lists[l]] - n;
            struct box_event e =
                starts[lists[l]][number & (sizes[lists[l]] - 1)];
            if (len > (int)sizeof (text) - 80)
                break;
            len += box_line(text + len, 78, &e, GPTCNT,
                            (const struct box_live *)LIVE);
            text[len++] = '\n';
        }
    ramlog_tail(text, len);
}

/* To the RAM log, and from there to the screen */
static void tell(const char *why)
{
    char line[80];

    box_event(BOX_STUCK, 1, (GPTCNT - main_seen) / 1000);
    ramlog_printf("box: %s, main thread last seen %lu ms ago", why,
                  (unsigned long)(GPTCNT - main_seen) / 1000);
    wdt_log_hang();
    for (int l = LISTS - 1; l >= 0; l--)
        for (int n = MIN(l == LIST_DATA ? 1 : 5, counts[l]); n > 0; n--)
        {
            uint32_t number = counts[l] - n;
            struct box_event e = starts[l][number & (sizes[l] - 1)];
            box_line(line, sizeof (line), &e, GPTCNT,
                     (const struct box_live *)LIVE);
            ramlog_puts(line);
        }
}

/* The main thread stands still: on the screen, until it goes on or the
 * watchdog acts. The start has its own, see start_tick(). */
static void watch(void)
{
    long still = current_tick - main_tick, unfed = current_tick - fed_tick;

    if (start_running() || !main_id)
    {
        fed_tick = current_tick;
        return;
    }
    bool hogged = !is_idle && current_tick - switch_tick >= STUCK_TICKS;
    bool now = (still >= STUCK_TICKS && !main_waits) || hogged ||
               unfed >= NO_WATCHDOG_TICKS;
    if (now && !stuck)
    {
        stuck_since = current_tick;
        tell(hogged ? "one thread keeps the CPU" :
             still >= STUCK_TICKS ? "stuck" : "goes round in circles");
        box_threads();
    }
    else if (!now && stuck)
    {
        box_event(BOX_STUCK, 0, (current_tick - stuck_since) * (1000 / HZ));
        ramlog_puts("box: goes on");
        start_hang_over();
    }
    stuck = now;
    if (stuck)
        start_show_hang(current_tick - stuck_since);
}

/* First of what the tick does, so that a hang in the rest shows */
void box_tick(void)
{
    extern char irq_guard[];

    if (!mine)
        return;
    store(&LIVE->tick, current_tick, GPTCNT,
          *(uint32_t *)(irq_guard + 0x3000 - 4), main_seen);

    /* What led to a hang must not be pushed out by the rest going on */
    if (main_id && !main_waits && GPTCNT - main_seen > FREEZE_US &&
        !start_running())
        fast_frozen = true;
    fast_left = FAST_PER_TICK;
    if (left_out && !fast_frozen)
    {
        box_event(BOX_MORE, left_out, 0);
        left_out = 0;
    }

    static uint32_t spent;
    const uint32_t begin = GPTCNT;

    /* often at the start, when much happens */
    long every = current_tick < HZ*10 ? HZ/5 : HZ;
    if (current_tick % every == 1)
    {
        box_threads();
        take_tail();
    }
    watch();

    /* What it costs, without the stores above */
    const uint32_t us = GPTCNT - begin;
    spent += us;
    if (us > LIVE->tick_most)
        LIVE->tick_most = us;
    if (current_tick % HZ == 0)
    {
        LIVE->tick_us = spent;
        spent = 0;
    }
}

struct box_bank *box_mine(void)
{
    return mine;
}

/* From here on events go there */
void box_record_in(struct box_bank *bank)
{
    starts[LIST_FAST] = bank->fast;
    starts[LIST_RARE] = bank->rare;
    starts[LIST_SD] = bank->sd;
    starts[LIST_DATA] = bank->data;
    fast_left = FAST_PER_TICK;
    main_seen = GPTCNT;
    box_drain();
    mine = bank;

    const uint32_t begin = GPTCNT;
    for (int i = 0; i < 32; i++)
        box_event(BOX_IRQ, 0, 0);
    bank->head.event_ns = (GPTCNT - begin) * 1000 / 32;
}
