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
/* The black box in RAM. Only for blackbox-, box*- and memcheck-ypr0n.c. */
#ifndef BLACKBOX_INTERNAL_H
#define BLACKBOX_INTERNAL_H

#include "system.h"
#include "imx37.h"
#include "mmu-imx37.h"
#include "blackbox-ypr0n.h"
#include "loader-info.h"
#include "marker-ypr0n.h"

/* Behind the RAM log, up to RESERVED_END (imx37.h). MBoot writes nothing
 * between 0x40408000 and 0x43e00000 (loader-info.h), the guard only its marker
 * and what it copies to 0x41000000, the menu only the RAM log and its own 8 MB
 * from there on (sections[] in mmu-imx37.c). */
#define BOX_SWITCHES    0x40420000      /* boxswitch-ypr0n.c */
#define BOX_LIVE        0x40421000      /* also in system-arm-classic.h */
#define BOX_BANKS       0x40430000
#define BOX_BANK_SIZE   0x40000
#define BOX_BANK_COUNT  4
#define BOX_BANKS_END   0x40530000      /* also in imx37.h */
#define BOX_COPY        0x40540000      /* of the code, memcheck-ypr0n.c */

/* Strongly ordered: a write has arrived before the next one starts */
#define BOX_AT(a)       ((void *)((a) + NOCACHE_BASE))

struct box_event
{
    uint32_t time;                      /* us, GPTCNT */
    uint8_t  kind;
    uint8_t  thread;                    /* slot | BOX_IN_IRQ | BOX_NO_IRQ */
    uint16_t number;                    /* counts on, in each list */
    uint32_t a, b;
};
#define BOX_IN_IRQ      0x40            /* in an interrupt */
#define BOX_NO_IRQ      0x80            /* interrupts were off */
#define BOX_SLOT        0x3f

/* Operations: bits 16 to 31 of a are the result. Bits 28 to 31: 0 = still under
 * way (and in bits 16 to 19 the step), 1 = good, else 1 - rc. Below that how
 * long it took: in 16 us, or in ms with bit 27. */
#define BOX_RESULT(a)   ((a) >> 28)

/* Separate lists: what comes all the time can't push out the rest */
enum { LIST_FAST, LIST_RARE, LIST_SD, LIST_DATA, LISTS };
#define FAST_EVENTS     2048
#define RARE_EVENTS     4096
#define SD_EVENTS       8192
#define DATA_EVENTS     64

#define BOX_THREADS     32
#define BOX_RETURNS     7
struct box_thread                       /* once a second */
{
    char name[8];
    uint8_t state, slot, stack_free, used;  /* free: words, 255 = or more */
    uint32_t pc, sp;
    uint32_t from[BOX_RETURNS];
};

/* The newest state. One of these, at a fixed place. */
struct box_live
{
    uint32_t irqs_off;      /* pc + 8 of who switched interrupts off last */
    uint32_t irq;           /* the last one, | 0x100 while it is handled */
    uint32_t thread;        /* slot, | 0x100 when idle */
    uint32_t wfi;           /* 1: the CPU was told to wait */
    uint32_t tick, tick_time, tick_pc, progress;    /* each tick; times in us */
    uint32_t session;
    uint32_t clock, clock_time;     /* the power chip's seconds, read when */
    uint32_t memory_rounds;
    uint32_t threads_time;
    uint32_t tick_us, tick_most;    /* box_tick(): in the last second; longest */
    uint32_t spare;
    struct box_thread threads[BOX_THREADS];
};

struct box_head
{
    uint32_t magic, session;
    char version[48];
    uint32_t reset_reason;
    struct start_marker marker;         /* as the guard and the menu left it */
    uint32_t start_time;
    uint32_t check;                     /* over all of the above */
    /* These change */
    uint32_t end;                       /* enum box_end ^ magic */
    uint32_t tries;                     /* to save it */
    uint32_t live_session;              /* what `live` belongs to */
    uint32_t switches;
    uint32_t event_ns;                  /* what one costs, measured */
};
#define BOX_MAGIC       0x584f4252      /* "RBOX" in memory */

struct box_bank
{
    struct box_head head;
    uint8_t unused[0x400 - sizeof (struct box_head)];
    struct box_event data[DATA_EVENTS];
    struct box_live live;               /* filled in by the next start */
    uint8_t unused2[0x800 - sizeof (struct box_live)];
    struct box_event fast[FAST_EVENTS];
    struct box_event rare[RARE_EVENTS];
    struct box_event sd[SD_EVENTS];
};

#define LIVE            ((volatile struct box_live *)BOX_AT(BOX_LIVE))

static inline void box_drain(void)
{
    asm volatile ("mcr p15, 0, %0, c7, c10, 4" : : "r"(0) : "memory");
}

/* NULL: nothing valid in this place */
struct box_bank *box_bank(int n);
/* The newest state goes to the bank it belongs to */
void box_keep_live(void);
enum box_end box_ended(const struct box_bank *bank);
/* It ended in a way that somebody wants to know about, and isn't saved */
bool box_unsaved(const struct box_bank *bank);
#ifdef YPR0N_BOX
struct box_bank *box_mine(void);        /* this session's, or NULL */
#else
#define box_mine()      ((struct box_bank *)NULL)
#endif
void box_record_in(struct box_bank *bank);
void box_new_switches(uint32_t values);
void box_threads(void);                 /* boxthreads-ypr0n.c, to LIVE */

struct box_list
{
    const struct box_event *events;
    int size;
    uint16_t first;                     /* number of the oldest one */
    int count, damaged;
};
void box_list(const struct box_bank *bank, int list, struct box_list *l);
/* The nth, 0 is the oldest. False: it is damaged */
bool box_list_get(const struct box_list *l, int n, struct box_event *e);
/* boxline-ypr0n.c: as text, without a newline. Times count from `now`. live:
 * for the names of the threads */
int box_line(char *buf, int size, const struct box_event *e, uint32_t now,
             const struct box_live *live);

/* boxreport-ypr0n.c: all of it as text, to box_put() in boxfile-ypr0n.c */
void box_report(const struct box_bank *bank, int max_lines);
void box_put(const char *text, int len);

const char *box_switch_name(int s);
uint32_t box_switch_values(void);

#endif /* BLACKBOX_INTERNAL_H */
