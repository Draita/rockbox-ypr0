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
/* The black box of a session as text. See boxfile-ypr0n.c for the file. */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "rbversion.h"
#include "timefuncs.h"
#include "blackbox-internal.h"
#include "ramlog.h"

#define RARE_US         30000000    /* before it went wrong */
#define FAST_US         100000

static void __attribute__((format(printf, 1, 2))) say(const char *fmt, ...)
{
    char line[200];
    va_list ap;

    va_start(ap, fmt);
    int len = vsnprintf(line, sizeof (line), fmt, ap);
    va_end(ap);
    box_put(line, MIN(len, (int)sizeof (line) - 1));
}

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

static bool last_of(const struct box_list *l, struct box_event *e)
{
    for (int n = l->count - 1; n >= 0; n--)
        if (box_list_get(l, n, e))
            return true;
    return false;
}

/** The report **/

const char *box_switch_name(int s)
{
    static const char * const names[SW_COUNT] =
    {
        [SW_CHARGE_350]   = "charge 350 mA",
        [SW_IDLE_WFI]     = "idle stops cpu",
        [SW_USB_AUDIO]    = "usb audio",
        [SW_DEEP_SLEEP]   = "deep sleep",
        [SW_MEMORY_CHECK] = "memory check",
        [SW_FAST_EVENTS]  = "fast events",
    };
    return names[s];
}

static const char *step_name(uint32_t step)
{
    switch (step)
    {
    case 1:             return "the guard had started the menu";
    case STEP_LOADING:  return "the menu was reading Rockbox";
    case STEP_ROCKBOX:  return "the menu had started Rockbox";
    case 4:             return "the menu had started Linux from the card";
    case 5:             return "the guard had started the recovery menu";
    case STEP_LINUX:    return "LightROM was asked for";
    default:            return "nothing";
    }
}

static void tell_marker(const struct start_marker *m)
{
    if (m->magic == MARKER_MAGIC && m->check == ~(m->magic ^ m->count ^ m->step))
        say("  Marker of guard and menu: %s, %u starts in a row\n",
            step_name(m->step), m->count);
    else
        say("  Marker of guard and menu: none that is valid "
            "(%08x %x %x)\n", m->magic, m->count, m->step);
}

static void tell_reset(uint32_t reason)
{
    say("  Reason of the reset before it: %s (%lx)\n",
        reason & 2 ? "the watchdog" : reason & 1 ? "a restart by software" :
        reason & 0x10 ? "switched on (the player says so after any reset, so "
                        "it tells nothing)" : "other", (unsigned long)reason);
}

static void tell_threads(const struct box_live *live, uint32_t last)
{
    static const char * const states[] =
        { "killed", "runs", "blocked", "asleep", "blk+tmo", "frozen" };

    say("\nTHREADS, %ld ms before the last sign of life. pc: where it goes on; "
        "then who called\n",
        (long)(int32_t)(last - live->threads_time) / 1000);
    for (int i = 0; i < BOX_THREADS; i++)
    {
        const struct box_thread *t = &live->threads[i];
        char name[9] = "";
        if (t->used != 1)
            continue;
        for (int n = 0; n < 8 && t->name[n] >= ' ' && t->name[n] < 127; n++)
        {
            name[n] = t->name[n];
            name[n + 1] = 0;
        }
        say("  t%-2d %-8s %-7s pc %08lx sp %08lx, stack free %s%d words, from",
            i, name, t->state < ARRAYLEN(states) ? states[t->state] : "?",
            (unsigned long)t->pc, (unsigned long)t->sp,
            t->stack_free == 255 ? ">" : "", t->stack_free);
        for (int n = 0; n < BOX_RETURNS && t->from[n]; n++)
            say(" %lx", (unsigned long)t->from[n]);
        say("\n");
    }
}

/* As the player itself measured it */
static void tell_cost(const struct box_bank *bank, const struct box_live *live,
                      const struct box_list *lists, uint32_t last)
{
    const uint32_t ns = bank->head.event_ns;
    struct box_event e;
    int n = 0;

    for (int l = 0; l < LISTS; l++)
        for (int i = lists[l].count - 1; i >= 0; i--)
            if (box_list_get(&lists[l], i, &e))
            {
                if (last - e.time > 1000000)
                    break;
                n++;
            }
    say("  Cost of recording: %lu ns for an event, %d in the last second; the "
        "tick's part %lu us a second, %lu us at once at most\n",
        (unsigned long)ns, n, (unsigned long)live->tick_us,
        (unsigned long)live->tick_most);
}

static void tell_events(const struct box_list *lists, uint32_t last,
                        uint32_t wrong, const struct box_live *live,
                        int max_lines)
{
    int at[LISTS] = { 0 }, lines = 0, total = 0;
    struct box_event e[LISTS];
    char line[160];
    /* `wrong`: when the main thread was last seen, can be long before */
    uint32_t rare_from = wrong - RARE_US, fast_from = wrong - FAST_US;

    say("\nEVENTS. Seconds before the last sign of life, thread, what. /irq: in "
        "an interrupt, /off: interrupts were off\n");
    for (int l = 0; l < LISTS; l++)
    {
        uint32_t from = l == LIST_FAST ? fast_from : rare_from;
        while (at[l] < lists[l].count &&
               (!box_list_get(&lists[l], at[l], &e[l]) ||
                (int32_t)(e[l].time - from) < 0))
            at[l]++;
        total += lists[l].count - at[l];
    }
    int skip = MAX(total - max_lines, 0);
    if (skip)
        say("  (%d older ones left out)\n", skip);

    for (;;)
    {
        int first = -1;
        for (int l = 0; l < LISTS; l++)
            if (at[l] < lists[l].count &&
                (first < 0 || (int32_t)(e[l].time - e[first].time) < 0))
                first = l;
        if (first < 0)
            break;
        if (skip > 0)
            skip--;
        else
        {
            int len = box_line(line, sizeof (line) - 1, &e[first], last, live);
            line[len++] = '\n';
            box_put(line, len);
            if (++lines % 256 == 0)
                yield();
        }
        do
            at[first]++;
        while (at[first] < lists[first].count &&
               !box_list_get(&lists[first], at[first], &e[first]));
    }
}

/* The RAM log from the start of that session on */
static void tell_log(uint32_t session)
{
    static char text[RAMLOG_TEXT_SIZE + 1];
    char start[32];
    int len = 0;

    int oldlevel = disable_irq_save();
    const struct ramlog_head *head = ramlog_find();
    if (head)
    {
        len = head->length;
        memcpy(text, head + 1, len);
    }
    restore_irq(oldlevel);
    text[len] = 0;

    snprintf(start, sizeof (start), "box: session %lu,", (unsigned long)session);
    const char *from = strstr(text, start);
    say("\nRAM LOG%s\n", from ? ", from that session on, this start included" :
                               ", all of it (that session's start is gone)");
    if (!from)
        from = text;
    box_put(from, text + len - from);
}

static const struct box_bank *session_bank(uint32_t session)
{
    for (int i = 0; i < BOX_BANK_COUNT; i++)
    {
        const struct box_bank *b = box_bank(i);
        if (b && b->head.session == session)
            return b;
    }
    return NULL;
}

void box_report(const struct box_bank *bank, int max_lines)
{
    static const char * const ends[] =
    {
        [BOX_RUNS]       = "it did not end by itself: a hang, the reset pin, or "
                           "Power held for long",
        [BOX_FORCED_OFF] = "Power was held until button.c gave up on Rockbox",
        [BOX_CRASH]      = "crash or panic, see the RAM log below",
        [BOX_GAVE_UP]    = "Rockbox restarted because it hung (start limit, or "
                           "battery not measured)",
    };
    static struct box_live live;
    struct box_list lists[LISTS];
    struct box_event e;
    char line[160];
    uint32_t last = bank->head.start_time;
    int damaged = 0;
    struct tm *tm = get_time();
    const enum box_end end = box_ended(bank);
    const bool has_live = bank->head.live_session == bank->head.session;

    memcpy(&live, &bank->live, sizeof (live));
    say("BLACK BOX of session %lu\n", (unsigned long)bank->head.session);
    say("Written %04d-%02d-%02d %02d:%02d:%02d by build %s\n",
        tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour,
        tm->tm_min, tm->tm_sec, RBVERSION);
    say("Addresses are of build %.47s\n", bank->head.version);
    say("\nHOW IT ENDED: %s\n", end < ARRAYLEN(ends) && ends[end] ? ends[end] : "?");

    /* The last sign of life: the last event or the last tick */
    for (int l = 0; l < LISTS; l++)
    {
        box_list(bank, l, &lists[l]);
        damaged += lists[l].damaged;
        if (last_of(&lists[l], &e) && (int32_t)(e.time - last) > 0)
            last = e.time;
    }
    const uint32_t last_event = last;
    if (has_live && (int32_t)(live.tick_time - last) > 0)
        last = live.tick_time;
    const int32_t dead = last - live.tick_time;
    uint32_t wrong = last;
    if (has_live && live.tick && (int32_t)(last - live.progress) > 0)
        wrong = live.progress;

    say("  The session lasted %lu s\n",
        (unsigned long)(last - bank->head.start_time) / 1000000);
    if (damaged)
        say("  %d events are damaged: the RAM was without power for a while, "
            "so this may be a normal power-off. Others can be wrong without "
            "showing it\n", damaged);
    if (!has_live)
        say("  The newest state was lost: other sessions came after it\n");
    else if (!live.tick)
        say("  The timer's interrupt had not started yet\n");
    else if (dead > 30000)
        say("  The timer's interrupt was dead: its last one came %ld ms before "
            "the last event\n", (long)dead / 1000);
    else
        say("  The timer's interrupt ran until the last event, or stopped less "
            "than 30 ms before it. From then on nothing is known: if a watchdog "
            "reset came, it stopped right there\n");

    say("\nWHAT IT WAS DOING\n");
    if (has_live)
    {
        const uint32_t slot = live.thread & 0xff;
        say("  Thread: t%lu%s%.8s%s\n", (unsigned long)slot, " ",
            slot < BOX_THREADS ? live.threads[slot].name : "?",
            live.thread & 0x100 ? ", nothing to do (idle)" : "");
        if (live.wfi)
            say("  THE CPU WAS STOPPED (WFI) and did not come back\n");
        say("  Interrupt: %lu, %s\n", (unsigned long)live.irq & 0xff,
            live.irq & 0x100 ? "BEING HANDLED when it stopped" : "was over");
        say("  The last tick interrupted %08lx\n", (unsigned long)live.tick_pc);
        if (live.irqs_off)
            say("  Interrupts were last switched off at %08lx%s\n",
                (unsigned long)live.irqs_off - 8,
                dead > 30000 ? " (and probably never on again)" : "");
        say("  The main thread was last seen %ld ms before the last sign of life\n",
            (long)(int32_t)(last - live.progress) / 1000);
        say("  Rounds of the memory check: %lu\n",
            (unsigned long)live.memory_rounds);
        tell_cost(bank, &live, lists, last);
    }
    for (int l = LISTS - 1; l >= 0; l--)
    {
        /* what has not ended, of the last ones */
        for (int n = MAX(lists[l].count - (l == LIST_DATA ? 1 : 200), 0);
             n < lists[l].count; n++)
            if (box_list_get(&lists[l], n, &e) &&
                (((e.kind == BOX_I2C || e.kind == BOX_SD) &&
                  BOX_RESULT(e.a) == 0) ||
                 (e.kind == BOX_DATA && !(e.a >> 31))))
            {
                box_line(line, sizeof (line), &e, last, &live);
                say("  UNFINISHED: %s\n", line);
            }
        if (last_of(&lists[l], &e))
        {
            box_line(line, sizeof (line), &e, last, &live);
            say("  Last %s: %s%s\n", l == LIST_FAST ? "switch/clock/interrupt" :
                l == LIST_RARE ? "of the rest" : l == LIST_SD ? "SD command" :
                "SD data block", line,
                e.time == last_event ? "   <-- THE VERY LAST" : "");
        }
    }

    say("\nTHE STARTS\n This session:\n");
    tell_reset(bank->head.reset_reason);
    tell_marker(&bank->head.marker);
    const struct box_bank *next = session_bank(bank->head.session + 1);
    const struct box_bank *mine = box_mine();
    say(" The one after it%s:\n", next ? "" : " is not in RAM; the present one");
    if (!next)
        next = mine;
    if (next)
    {
        tell_reset(next->head.reset_reason);
        tell_marker(&next->head.marker);
    }
    if (has_live && live.clock && mine && LIVE->clock)
    {
        /* both by the clock in the power chip, which runs on */
        long gap = LIVE->clock -
                   (long)(LIVE->clock_time - mine->head.start_time) / 1000000 -
                   (live.clock + (long)(int32_t)(last - live.clock_time) / 1000000);
        say("  From the last sign of life to the present start: about %ld s\n", gap);
    }
    say(" Lines of the menu, if it came that far, are in the RAM log below. "
        "MBoot leaves nothing\n");

    say("\nSWITCHES then:");
    for (int i = 0; i < SW_COUNT; i++)
        say("%s %s %s", i ? "," : "", box_switch_name(i),
            bank->head.switches >> i & 1 ? "on" : "off");
    say("\n");

    if (has_live)
        tell_threads(&live, last);
    tell_events(lists, last, wrong, &live, max_lines);
    tell_log(bank->head.session);
}
