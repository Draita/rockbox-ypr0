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
/* The black box: the lists of a session read back, and when things were. */

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "blackbox-internal.h"

/** What is in a box **/

void box_list(const struct box_bank *bank, int list, struct box_list *l)
{
    static const uint16_t sizes[LISTS] =
        { FAST_EVENTS, RARE_EVENTS, SD_EVENTS, DATA_EVENTS };
    const struct box_event *events[LISTS] =
        { bank->fast, bank->rare, bank->sd, bank->data };
    const int size = sizes[list];
    bool found = false;
    uint16_t newest = 0;

    l->events = events[list];
    l->size = size;
    l->count = l->damaged = 0;
    l->first = 0;

    /* Each number belongs in one place. The newest one also has the one before
     * it: a single damaged number doesn't count. */
    for (int i = 0; i < size; i++)
    {
        struct box_event e = l->events[i];
        if (e.kind == BOX_NONE || e.kind >= BOX_KINDS ||
            (e.number & (size - 1)) != i)
            continue;
        if (e.number != 0 &&
            l->events[(i - 1) & (size - 1)].number != (uint16_t)(e.number - 1))
            continue;
        if (!found || (int16_t)(e.number - newest) > 0)
            newest = e.number;
        found = true;
    }
    if (!found)
        return;

    /* Full, or still in its first round? Then the place after it is empty. */
    const struct box_event *next = &l->events[(newest + 1) & (size - 1)];
    l->count = next->kind == BOX_NONE && next->time == 0 ?
               (newest & (size - 1)) + 1 : size;
    l->first = newest - l->count + 1;
    for (int i = 0; i < l->count; i++)
    {
        struct box_event e;
        l->damaged += !box_list_get(l, i, &e);
    }
}

bool box_list_get(const struct box_list *l, int n, struct box_event *e)
{
    uint16_t number = l->first + n;
    *e = l->events[number & (l->size - 1)];
    return e->number == number && e->kind != BOX_NONE && e->kind < BOX_KINDS;
}

/** Times. GPTCNT is back at 0 after 71 minutes, so no two times are compared.
 ** What counts is how long before the last sign of life something was, in 64
 ** bits: from the newest event back, one by one. Between two are never more than
 ** 30 minutes, box_tick() sees to that. **/

void box_walk_start(struct box_walk *w, const struct box_list *l)
{
    w->l = l;
    w->n = l->count;
}

/* The next older one, false: there is none */
bool box_walk_back(struct box_walk *w)
{
    const bool first = w->n == w->l->count;
    const uint32_t later = w->e.time;

    while (--w->n >= 0)
        if (box_list_get(w->l, w->n, &w->e))
        {
            w->age = first ? w->l->newest_age : w->age + (later - w->e.time);
            return true;
        }
    return false;
}

/* And the next newer one */
bool box_walk_on(struct box_walk *w)
{
    const uint32_t before = w->e.time;

    while (++w->n < w->l->count)
        if (box_list_get(w->l, w->n, &w->e))
        {
            w->age -= w->e.time - before;
            return true;
        }
    return false;
}

bool box_last_of(const struct box_list *l, struct box_walk *w)
{
    box_walk_start(w, l);
    while (box_walk_back(w))
        if (w->e.kind != BOX_TIME)
            return true;
    return false;
}

/* Fills in newest_age of the lists too */
void box_find_end(const struct box_bank *bank, const struct box_live *live,
                  struct box_list *lists, struct box_ending *end)
{
    int64_t after[LISTS];               /* us: the newest event after `base` */
    uint32_t base = bank->head.start_time;
    struct box_walk w;

    end->has_live = bank->head.live_session == bank->head.session;
    end->ticked = end->has_live && live->tick;
    end->dead = end->main_age = 0;
    if (end->ticked)
        base = live->tick_time;

    for (int l = 0; l < LISTS; l++)
    {
        lists[l].newest_age = 0;
        after[l] = 0;
        box_walk_start(&w, &lists[l]);
        if (!box_walk_back(&w))
            continue;
        /* The tick noted how far the list was, so this needs no guess */
        const uint16_t at_tick = live->counts[l / 2] >> (l % 2 * 16);
        if (!end->has_live && l == 0)
            base = w.e.time;
        if (!end->has_live)
            after[l] = (int32_t)(w.e.time - base);
        else if (!end->ticked || (int16_t)(w.e.number - at_tick) >= 0)
            after[l] = (uint32_t)(w.e.time - base);
        else
            after[l] = -(int64_t)(uint32_t)(base - w.e.time);
        end->dead = MAX(end->dead, after[l]);
    }
    for (int l = 0; l < LISTS; l++)
        lists[l].newest_age = end->dead - after[l];

    end->seconds = end->dead / 1000000;
    if (end->ticked)
    {
        end->seconds = ((uint64_t)live->tick * (1000000 / HZ) + end->dead) /
                       1000000;
        if (!live->waits)
            end->main_age = end->dead + (int64_t)(live->tick - live->progress) *
                                        (1000000 / HZ);
    }
    else if (!end->has_live)
    {
        /* At least that long: from a time mark, or the oldest one there is */
        for (int l = 0; l < LISTS; l++)
        {
            box_walk_start(&w, &lists[l]);
            while (box_walk_back(&w))
            {
                uint32_t seconds = w.age / 1000000 +
                                   (w.e.kind == BOX_TIME ? w.e.a / HZ : 0);
                end->seconds = MAX(end->seconds, seconds);
            }
        }
    }
}
