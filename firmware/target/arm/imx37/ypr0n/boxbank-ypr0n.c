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
/* The black box: a bank in RAM for each session, and which one is next. A bank
 * with something in it that wasn't saved is never used again. */

#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "rbversion.h"
#include "blackbox-internal.h"
#include "ramlog.h"

static struct box_bank *mine;           /* this session's, if it records */

static uint32_t head_check(const struct box_head *h)
{
    uint32_t sum = 5381;
    const uint32_t *w = (const uint32_t *)h;
    while (w < &h->check)
        sum = sum * 33 + *w++;
    return ~sum;
}

enum box_place box_place(int n)
{
    const struct box_head *h = BOX_AT(BOX_BANKS + n * BOX_BANK_SIZE);

    if (h->magic == BOX_MAGIC && h->layout != BOX_LAYOUT &&
        h->layout_check == ~h->layout)
        return PLACE_OTHER_BUILD;
    if (h->magic == BOX_MAGIC && h->check == head_check(h))
        return PLACE_GOOD;
    /* RAM that lost its contents has more than 4 wrong bits */
    return __builtin_popcount(h->magic ^ BOX_MAGIC) <= 4 ? PLACE_DAMAGED :
                                                           PLACE_EMPTY;
}

static uint32_t let_go;                 /* session, by box_start() */
static int damaged;                     /* used again by box_start() */

void box_places_log(void)
{
    for (int i = 0; i < BOX_BANK_COUNT; i++)
    {
        struct box_head *h = BOX_AT(BOX_BANKS + i * BOX_BANK_SIZE);
        enum box_place place = box_place(i);

        if (place == PLACE_OTHER_BUILD)
            ramlog_printf("box: one of another build (layout %u) is kept, this "
                          "build can't read it", (unsigned int)h->layout);
        if (place == PLACE_DAMAGED)
        {
            damaged++;
            h->magic = 0;
        }
    }
    if (let_go)
        ramlog_printf("box: session %lu of another build made place for this one",
                      (unsigned long)let_go);
    let_go = 0;
    if (damaged)
        ramlog_printf("box: %d with a damaged header, given up", damaged);
    damaged = 0;
}

struct box_bank *box_bank(int n)
{
    return box_place(n) == PLACE_GOOD ?
           BOX_AT(BOX_BANKS + n * BOX_BANK_SIZE) : NULL;
}

void box_keep_live(void)
{
    for (int n = 0; n < BOX_BANK_COUNT; n++)
    {
        struct box_bank *bank = box_bank(n);
        if (bank && bank != mine && LIVE->session == bank->head.session &&
            bank->head.live_session != bank->head.session)
        {
            memcpy(&bank->live, (void *)LIVE, sizeof (struct box_live));
            bank->head.live_session = bank->head.session;
        }
    }
}

enum box_end box_ended(const struct box_bank *bank)
{
    uint32_t end = bank->head.end ^ BOX_MAGIC;
    return end < BOX_ENDS ? end : BOX_RUNS;
}

bool box_unsaved(const struct box_bank *bank)
{
    enum box_end end = box_ended(bank);
    return bank != mine && end != BOX_OFF && end != BOX_RESTART &&
           end != BOX_SAVED;
}

#ifdef YPR0N_BOX
void box_end(enum box_end end)
{
    if (mine && box_ended(mine) == BOX_RUNS)
        mine->head.end = end ^ BOX_MAGIC;
    box_drain();
}

void box_new_switches(uint32_t values)
{
    if (mine)
        mine->head.switches = values;
}

/* tell_log() in boxreport-ypr0n.c looks for this */
void box_log_start(void)
{
    box_places_log();
    if (mine)
        ramlog_printf("box: session %lu, %s", (unsigned long)mine->head.session,
                      mine->head.version);
    else
        ramlog_puts("box: no free place, this session is not recorded");
}

/* Of code and constants, also to be found from rockbox.r0n (test/boxid.py) */
static uint32_t image_id(void)
{
    extern char _loadaddress[], _rodataend[];
    uint32_t sum = 5381;
    for (uint32_t *w = (uint32_t *)_loadaddress; w < (uint32_t *)_rodataend; w++)
        sum = sum * 33 + *w;
    return sum;
}

#define WDOG_WRSR_TOUT  (1 << 1)        /* as in system-imx37.c */

static bool idle_hung;

bool box_idle_hung(void)
{
    return idle_hung;
}

/* Did the last session stop the CPU when idle, and not end by itself? Saved: only
 * those that didn't are. After a watchdog reset nobody asks further. */
static bool look_at_last(uint32_t reset_reason)
{
    const struct box_bank *last = NULL;

    for (int i = 0; i < BOX_BANK_COUNT; i++)
    {
        const struct box_bank *b = box_bank(i);
        if (b && (!last || b->head.session > last->head.session))
            last = b;
    }
    if (reset_reason & WDOG_WRSR_TOUT)
        return true;
    return last && box_ended(last) != BOX_OFF && box_ended(last) != BOX_RESTART &&
           (last->head.switches & (1u << SW_IDLE_WFI | 1u << SW_IDLE_PLAIN));
}

void box_start(uint32_t reset_reason)
{
    extern char _end[];
    char version[sizeof (((struct box_head *)0)->version)] = "";
    struct box_bank *use = NULL;
    uint32_t session = 0;
    int waiting = 0;

    /* The variables must end before all this, see app.lds */
    if ((uint32_t)_end > RAMLOG_ADDR || sizeof (struct box_bank) > BOX_BANK_SIZE)
        return;

    idle_hung = look_at_last(reset_reason);
    box_keep_live();
    for (int i = 0; i < BOX_BANK_COUNT; i++)
    {
        struct box_bank *bank = box_bank(i);
        if (bank)
            session = MAX(session, bank->head.session);
        if (box_place(i) == PLACE_OTHER_BUILD ||
            (bank && box_unsaved(bank)))
        {
            waiting++;
            continue;
        }
        if (!use)
        {
            use = BOX_AT(BOX_BANKS + i * BOX_BANK_SIZE);
            damaged += box_place(i) == PLACE_DAMAGED;
        }
    }
    /* No place: this build can't save one of another layout, the oldest goes */
    for (int i = 0; i < BOX_BANK_COUNT && (!use || let_go); i++)
    {
        struct box_bank *other = BOX_AT(BOX_BANKS + i * BOX_BANK_SIZE);
        if (box_place(i) == PLACE_OTHER_BUILD &&
            (!use || other->head.session < use->head.session))
        {
            use = other;
            let_go = MAX(use->head.session, 1u);
        }
    }
    if (!use)
        return;     /* `mine` stays NULL, box_save() tells */

    use->head.magic = 0;
    memset(use, 0, sizeof (*use));
    use->head.layout = BOX_LAYOUT;
    use->head.layout_check = ~BOX_LAYOUT;
    use->head.session = session + 1;
    /* the date of two builds can be the same, what is in them isn't */
    snprintf(version, sizeof (version), "%s id %08lx", RBVERSION,
             (unsigned long)image_id());
    memcpy(use->head.version, version, sizeof (version));
    use->head.reset_reason = reset_reason;
    use->head.marker = *(volatile struct start_marker *)UNCACHED_ADDR(MARKER_ADDR);
    use->head.start_time = GPTCNT;
    use->head.end = BOX_RUNS ^ BOX_MAGIC;
    use->head.magic = BOX_MAGIC;
    use->head.check = head_check(&use->head);

    memset((void *)LIVE, 0, sizeof (struct box_live));
    LIVE->session = session + 1;

    box_drain();
    mine = use;
    box_record_in(use);
    box_text(waiting ? "start, unsaved" : "start");
}
#endif /* YPR0N_BOX */
