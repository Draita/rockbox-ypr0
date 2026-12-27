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
    /* Each tick, in two bursts. progress: tick in which the main thread ran */
    uint32_t tick, tick_time, tick_pc, progress;
    uint32_t counts[2];     /* of each list, 16 bits: what is newer came later */
    uint32_t waits;         /* the main thread waits for a button, that's fine */
    uint32_t asleep;        /* s, in imx37_sleep(). The first tick after it: 0 */
    uint32_t session;
    uint32_t clock, clock_tick;     /* the power chip's seconds, read when */
    uint32_t memory_rounds;
    uint32_t threads_time;
    uint32_t tick_us, tick_most;    /* box_tick(): in the last second; longest */
    uint32_t spare;
    struct box_thread threads[BOX_THREADS];
};

struct box_head
{
    /* These four stay as they are in every version, so that a build can tell
     * a box of another one, and which is the oldest */
    uint32_t magic, layout, layout_check, session;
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
#define BOX_LAYOUT      4               /* another number for any change here, or
                                         * of the enums in blackbox-ypr0n.h */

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

enum box_place { PLACE_EMPTY, PLACE_GOOD, PLACE_DAMAGED, PLACE_OTHER_BUILD };
enum box_place box_place(int n);
/* Tells about the last two. A damaged one is given up, the other is kept. */
void box_places_log(void);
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
/* boxthreads-ypr0n.c, to LIVE: one (false: there is none), or all */
bool box_thread(int n);
void box_threads(void);
/* The last ones of a list, the oldest first, and how long ago in us */
int box_recent(int list, int want, struct box_event *e, int64_t *age);
/* How many there were in all, how many are kept, and one by its number */
uint32_t box_count(int list);
int box_size(int list);
void box_get(int list, uint32_t number, struct box_event *e);
/* boxtail-ypr0n.c: for the RAM log, in a thread; and all at once */
void box_tail_tick(void);
void box_tail_start(void);
void box_tell_stuck(const char *why, long ms);

struct box_list
{
    const struct box_event *events;
    int size;
    uint16_t first;                     /* number of the oldest one */
    int count, damaged;
    int64_t newest_age;                 /* us, box_find_end() */
};
void box_list(const struct box_bank *bank, int list, struct box_list *l);
/* The nth, 0 is the oldest. False: it is damaged */
bool box_list_get(const struct box_list *l, int n, struct box_event *e);
/* boxlist-ypr0n.c, about times too. From the newest one back, after
 * box_find_end(): */
struct box_walk
{
    const struct box_list *l;
    struct box_event e;
    int n;                              /* e is this one */
    int64_t age;
    int64_t slept;                      /* us asleep, between e and the newest */
};

/* us from an event to the next one of its list. For BOX_SLEPT that is the time
 * asleep and what was before it: b is what GPTCNT made of the sleep. With
 * BOX_ROUNDS in a there are events of the sleep itself, b: ms GPTCNT missed. */
#define BOX_ROUNDS      (1u << 31)
int64_t box_gap(uint32_t from, const struct box_event *to);
/* us of it asleep, 0 for other events */
int64_t box_asleep_in(const struct box_event *e);
void box_walk_start(struct box_walk *w, const struct box_list *l);
/* The next older one, the first time the newest. False: there is none. */
bool box_walk_back(struct box_walk *w);
bool box_walk_on(struct box_walk *w);   /* the next newer one */
/* The newest that isn't a time mark */
bool box_last_of(const struct box_list *l, struct box_walk *w);

struct box_ending
{
    bool has_live, ticked;
    int64_t dead;                       /* us: last sign of life after the last tick */
    int64_t awake;                      /* us: of that, not asleep */
    int64_t main_age;                   /* us: the main thread was seen */
    uint32_t seconds;                   /* that the session lasted */
};

/* Fills in newest_age of the lists too */
void box_find_end(const struct box_bank *bank, const struct box_live *live,
                  struct box_list *lists, struct box_ending *end);
/* boxline-ypr0n.c: as text, without a newline. age: us ago. live: for the names
 * of the threads */
int box_line(char *buf, int size, const struct box_event *e, int64_t age,
             const struct box_live *live);

/* boxreport-ypr0n.c: all of it as text, to box_put() in boxfile-ypr0n.c */
void box_report(const struct box_bank *bank, int max_lines);
void box_put(const char *text, int len);

const char *box_switch_name(int s);
uint32_t box_switch_values(void);

#endif /* BLACKBOX_INTERNAL_H */
