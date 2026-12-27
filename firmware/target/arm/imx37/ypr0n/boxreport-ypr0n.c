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

/** The report **/

const char *box_switch_name(int s)
{
    static const char * const names[SW_COUNT] =
    {
        [SW_CHARGE_350]   = "charge 350 mA",
        [SW_USB_AUDIO]    = "usb audio",
        [SW_DEEP_SLEEP]   = "deep sleep",
        [SW_MEMORY_CHECK] = "memory check",
        [SW_FAST_EVENTS]  = "fast events",
        [SW_SD_DETAIL]    = "sd detail",
        [SW_CPU_SLOW]     = "cpu saves power",
        [SW_USB_CONSOLE]  = "usb console",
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
        reason & 0x10 ? "switched on (also with Power after a hang: the "
                        "player goes off then)" : "other", (unsigned long)reason);
}

static void tell_threads(const struct box_live *live, int64_t dead)
{
    static const char * const states[] =
        { "killed", "runs", "blocked", "asleep", "blk+tmo", "frozen" };

    say("\nTHREADS, from %ld ms before the last sign of life on. pc: where it goes "
        "on; then who called\n",
        (long)((dead + (uint32_t)(live->tick_time - live->threads_time)) / 1000));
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
                      const struct box_list *lists)
{
    struct box_walk w;
    int n = 0;

    for (int l = 0; l < LISTS; l++)
    {
        box_walk_start(&w, &lists[l]);
        while (box_walk_back(&w) && w.age <= 1000000)
            n++;
    }
    say("  Cost of recording: %lu ns for an event, %d in the last second; the "
        "tick's part %lu us a second, %lu us at once at most\n",
        (unsigned long)bank->head.event_ns, n, (unsigned long)live->tick_us,
        (unsigned long)live->tick_most);
}

/* main_age: what led to it can be long before the last sign of life */
static void tell_events(const struct box_list *lists, int64_t main_age,
                        const struct box_live *live, int max_lines)
{
    struct box_walk w[LISTS];
    bool more[LISTS];
    int lines = 0, total = 0;
    char line[180];

    say("\nEVENTS. Seconds before the last sign of life, thread, what. /irq: in "
        "an interrupt, /off: interrupts were off\n");
    for (int l = 0; l < LISTS; l++)
    {
        int64_t from = main_age + (l == LIST_FAST ? FAST_US : RARE_US);
        int found = 0;

        box_walk_start(&w[l], &lists[l]);
        while (box_walk_back(&w[l]) && w[l].age <= from)
            found++;
        total += found;
        /* one too far now, or before the oldest */
        if (w[l].n < 0)
        {
            box_walk_start(&w[l], &lists[l]);
            for (int i = 0; i < found; i++)
                box_walk_back(&w[l]);
            more[l] = found > 0;
        }
        else
            more[l] = found > 0 && box_walk_on(&w[l]);
    }
    int skip = MAX(total - max_lines, 0);
    if (skip)
        say("  (%d older ones left out)\n", skip);

    for (;;)
    {
        int first = -1;
        for (int l = 0; l < LISTS; l++)
            if (more[l] && (first < 0 || w[l].age > w[first].age))
                first = l;
        if (first < 0)
            break;
        if (skip > 0)
            skip--;
        else
        {
            int len = box_line(line, sizeof (line) - 1, &w[first].e,
                               w[first].age, live);
            line[len++] = '\n';
            box_put(line, len);
            if (++lines % 256 == 0)
                yield();
        }
        more[first] = box_walk_on(&w[first]);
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
    struct box_ending at_end;
    struct box_walk w;
    char line[180];
    int damaged = 0;
    struct tm *tm = get_time();
    const enum box_end end = box_ended(bank);

    memcpy(&live, &bank->live, sizeof (live));
    say("BLACK BOX of session %lu\n", (unsigned long)bank->head.session);
    say("Written %04d-%02d-%02d %02d:%02d:%02d by build %s\n",
        tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour,
        tm->tm_min, tm->tm_sec, RBVERSION);
    say("Addresses are of build %.47s\n", bank->head.version);
    say("\nHOW IT ENDED: %s\n", end < ARRAYLEN(ends) && ends[end] ? ends[end] : "?");
    say(" After a freeze the player goes off by itself. Press Power shortly then, and "
        "soon:\n this is in RAM, that lasted 35 s without power, longer isn't "
        "measured. Don't hold it.\n");
    say(" Let Rockbox start, whichever does: it saves this. After a "
        "freeze in a pause of the CPU\n it now has \"CPU Pauses when Idle\" off: put "
        "it on again if wanted.\n");

    for (int l = 0; l < LISTS; l++)
    {
        box_list(bank, l, &lists[l]);
        damaged += lists[l].damaged;
    }
    box_find_end(bank, &live, lists, &at_end);
    const bool has_live = at_end.has_live;
    const long dead = at_end.awake / 1000;

    say("  The session lasted %s%lu s, without the time asleep\n", has_live ? "" : "at least ",
        (unsigned long)at_end.seconds);
    if (damaged)
        say("  %d events are damaged: the RAM was without power for a while, "
            "so this may be a normal power-off. Others can be wrong without "
            "showing it\n", damaged);
    if (has_live && live.asleep)
        say("  IT WAS ASLEEP, for %lu s until the last round. In deep sleep the "
            "times below leave that out\n", (unsigned long)live.asleep);
    if (!has_live)
        say("  The newest state was lost: other sessions came after it\n");
    else if (!live.tick)
        say("  The timer's interrupt had not started yet\n");
    else if (dead > 30)
        say("  The timer's interrupt was dead: its last one came %ld ms before "
            "the last event. Asleep it has none\n", dead);
    else
        say("  The timer's interrupt ran until the last event, or stopped less "
            "than 30 ms before it. From then on nothing is known: if a watchdog "
            "reset came, it stopped right there\n");

    say("\nWHAT IT WAS DOING. A hang in an access to a register that isn't "
        "recorded shows as the last step before it\n");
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
            say("  Interrupts were last switched off at %08lx. That can be over; "
                "not known are those of the scheduler itself\n",
                (unsigned long)live.irqs_off - 8);
        if (live.waits)
            say("  The main thread was waiting for a button\n");
        else
            say("  The main thread was last seen %ld ms before the last sign of "
                "life\n", (long)((at_end.main_age - at_end.dead + at_end.awake) / 1000));
        say("  Rounds of the memory check: %lu\n",
            (unsigned long)live.memory_rounds);
        tell_cost(bank, &live, lists);
    }
    for (int l = LISTS - 1; l >= 0; l--)
    {
        /* what has not ended, of the last ones */
        box_walk_start(&w, &lists[l]);
        for (int n = l == LIST_DATA ? 1 : 200; n > 0 && box_walk_back(&w); n--)
            if (((w.e.kind == BOX_I2C || w.e.kind == BOX_SD) &&
                 BOX_RESULT(w.e.a) == 0) ||
                (w.e.kind == BOX_DATA && !(w.e.a >> 31)))
            {
                box_line(line, sizeof (line), &w.e, w.age, &live);
                say("  UNFINISHED: %s\n", line);
            }
        if (box_last_of(&lists[l], &w))
        {
            box_line(line, sizeof (line), &w.e, w.age, &live);
            say("  Last %s: %s%s\n", l == LIST_FAST ? "switch/clock/interrupt" :
                l == LIST_RARE ? "of the rest" : l == LIST_SD ? "SD command" :
                "SD data block", line,
                w.age == 0 ? "   <-- THE VERY LAST" : "");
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
        long gap = LIVE->clock - (long)(LIVE->clock_tick / HZ) -
                   (live.clock + (long)((live.tick - live.clock_tick) / HZ) +
                    (long)(at_end.dead / 1000000));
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
        tell_threads(&live, at_end.dead);
    tell_events(lists, at_end.main_age, &live, max_lines);
    tell_log(bank->head.session);
}
