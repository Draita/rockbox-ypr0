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
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "thread.h"
#ifndef PCM_YPR0N_SDMA
#include "pcm-ypr0n.h"
#endif
#include "blackbox-internal.h"
#include "ramlog.h"
#include "start-ypr0n.h"
#include "../../../../kernel/thread-internal.h"

#define FAST_PER_TICK   40          /* so the list has half a second or more */
#define FREEZE_TICKS    (HZ/2)      /* main thread stands still: keep the list */
#define STUCK_TICKS     (HZ*8)
#define NO_WATCHDOG_TICKS (HZ*60)   /* it runs, but nobody feeds */
#define MARK_TICKS      (HZ*60*30)  /* GPTCNT is back at 0 after 71 minutes */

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

static uint32_t record(int list, enum box_kind kind, uint32_t a, uint32_t b)
{
    int cpsr = irq_off();

    if (list == LIST_FAST && kind != BOX_TIME && kind != BOX_SLEPT)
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

/* Where an operation is, to add how it ended: 0 or list + 1 << 16 | number */
uint32_t box_event(enum box_kind kind, uint32_t a, uint32_t b)
{
    return mine ? record(list_of(kind), kind, a, b) : 0;
}

uint32_t box_count(int list)
{
    return counts[list];
}

int box_size(int list)
{
    return sizes[list];
}

void box_get(int list, uint32_t number, struct box_event *e)
{
    *e = starts[list][number & (sizes[list] - 1)];
}

/* The marks see to it that there are never more than 30 minutes between two */
int box_recent(int list, int want, struct box_event *e, int64_t *age)
{
    int n = MIN(want, (int)MIN(counts[list], (uint32_t)sizes[list]));
    const uint32_t later = GPTCNT;
    int64_t sum = 0;

    for (int i = n - 1; i >= 0; i--)
    {
        uint32_t number = counts[list] - (n - i);
        e[i] = starts[list][number & (sizes[list] - 1)];
        sum += i < n - 1 ? box_gap(e[i].time, &e[i + 1]) :
                           (int64_t)(later - e[i].time);
        age[i] = sum;
    }
    return n;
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
    if (!box_on(SW_SD_DETAIL))
        sd_a |= SD_STEP_UNKNOWN << 16;
    slept = false;
    sd_time = GPTCNT;
    sd_event = box_event(BOX_SD, sd_a, argument);
}

void box_sd_step(enum box_sd_step step)
{
    volatile struct box_event *e = box_on(SW_SD_DETAIL) ? find(sd_event) : NULL;
    if (!e)
        return;
    e->a = sd_a | step << 16;
    box_drain();
}

void box_sd_end(int rc)
{
    volatile struct box_event *e = find(sd_event);
    if (e)
        e->a = (sd_a & 0xffff) | result(rc, sd_time);
    sd_event = 0;
    box_data_done();
}

/* a: words done, IRQSTAT without its empty bits, 14 = write, 15 = done */
void box_data_now(uint32_t words, bool write, uint32_t irqstat, uint32_t prsstat)
{
    uint32_t irq = (irqstat & 0x3f) | (irqstat >> 16 & 0x7f) << 6 |
                   (irqstat >> 28 & 1) << 13;

    box_data_done();        /* the one before, if that wasn't told */
    data_a = (words & 0xffff) | (irq | write << 14) << 16;
    data_event = box_event(BOX_DATA, data_a, prsstat);
}

void box_data_done(void)
{
    volatile struct box_event *e = find(data_event);
    if (e)
        e->a = data_a | 1u << 31;
    data_event = 0;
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
    main_tick = fed_tick = current_tick;
}

void box_progress(void)
{
    fed_tick = main_tick = current_tick;
}

void box_main_waits(void)
{
    main_waits = true;
}

void box_clock(uint32_t seconds)
{
    if (!mine)
        return;
    LIVE->clock_tick = current_tick;
    LIVE->clock = seconds;
}

/** Sleep: hours without a tick, and GPTCNT goes on in some levels only **/

static uint32_t sleep_from, sleep_last;
static uint64_t sleep_gpt;              /* us, what GPTCNT told */

void box_sleeps(void)
{
    sleep_from = sleep_last = GPTCNT;
    sleep_gpt = 0;
}

void box_asleep(uint32_t seconds)
{
    uint32_t now = GPTCNT;

    sleep_gpt += now - sleep_last;
    sleep_last = now;
    if (!mine)
        return;
    LIVE->asleep = seconds;
    box_drain();
}

void box_slept(void)
{
    if (!mine)
        return;
    const uint32_t seconds = LIVE->asleep;
    box_asleep(seconds);
    /* GPTCNT is exact, if it went on */
    int64_t difference = sleep_gpt - seconds * 1000000ll;
    bool went_on = llabs(difference) < 2000000 + seconds * 1000ll;
    uint32_t ms = went_on ? sleep_gpt / 1000 : seconds * 1000;

    for (int l = 0; l < LISTS; l++)
        if (l == LIST_RARE)     /* has the steps of each round */
            record(l, BOX_SLEPT, ms | BOX_ROUNDS,
                   went_on ? 0 : ms - (uint32_t)(sleep_gpt / 1000));
        else
            record(l, BOX_SLEPT, ms, sleep_last - sleep_from);
    LIVE->asleep = 0;
    box_drain();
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
        box_tell_stuck(hogged ? "one thread keeps the CPU" : still >= STUCK_TICKS ?
                       "stuck" : "goes round in circles", still * (1000 / HZ));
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
          *(uint32_t *)(irq_guard + 0x3000 - 4), main_tick);
    store(&LIVE->counts[0], (counts[0] & 0xffff) | counts[1] << 16,
          (counts[2] & 0xffff) | counts[3] << 16, main_waits, 0);
    if (current_tick % MARK_TICKS == 0)
        for (int l = 0; l < LISTS; l++)
            record(l, BOX_TIME, current_tick, 0);

    /* What led to a hang must not be pushed out by the rest going on */
    if (main_id && !main_waits && current_tick - main_tick > FREEZE_TICKS &&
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

#if defined(HAVE_ADJUSTABLE_CPU_FREQ) && !defined(PCM_YPR0N_SDMA)
    /* At 200 MHz a step takes about as long as the sound's FIFO lasts, so fill
     * it first, as cpufreq-imx37.c does. Else in the next tick. */
    if (pcm_ypr0n_can_wait())
    {
        pcm_ypr0n_feed();
        box_tail_step();
        pcm_ypr0n_feed();
    }
#else
    box_tail_step();
#endif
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
    box_drain();
    mine = bank;

    const uint32_t begin = GPTCNT;
    for (int i = 0; i < 32; i++)
        box_event(BOX_IRQ, 0, 0);
    bank->head.event_ns = (GPTCNT - begin) * 1000 / 32;
}
