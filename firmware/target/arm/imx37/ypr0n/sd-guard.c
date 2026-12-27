/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 The Rockbox team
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

/*
 * The last check before a sector is written. It does not use the file system
 * code above it, so that a mistake there, or in a caller, can not reach what
 * belongs to somebody else.
 *
 * sdguard_start() reads both FATs and all folders of the card. After that a
 * bitmap tells for each cluster if it is in use and if it is ours: part of
 * /.rocknative or /Playlists or of anything in them (in the debug build only
 * /.rocknative/debug and debug-rockbox next to it). From then on, for each
 * write:
 *
 *  - file data goes to clusters which are ours or free, and for a free one
 *    the FAT on the card is asked again;
 *  - a folder sector must be one of ours, and what changes in it is compared
 *    with the card: entries may only lead to clusters which are ours;
 *  - a FAT sector is compared with the card: only entries of clusters which
 *    are ours or free may change, and only to lead to clusters which are ours;
 *  - the second FAT is written first, so that a card which stores something
 *    else spoils the copy that nobody reads;
 *  - in FSInfo only the two counters may change;
 *  - all else is refused: partition table, boot sector, root folder, other
 *    folders, other partitions.
 *
 * What it can not see: whether data goes to the right one of our own files.
 *
 * With USB the whole card can go to a PC for a while, see sdguard_lend(). What
 * the PC writes is not looked at, but everything is checked again afterwards.
 */

#include "config.h"
#include <string.h>
#include "system.h"
#include "kernel.h"
#include "core_alloc.h"
#include "storage.h"
#include "ata_idle_notify.h"
#include "crc32.h"
#include "disk_cache.h"
#if defined(YPR0N_USB_HW) || defined(YPR0N_BACKGROUND_CHECK)
#include "thread.h"
#include "fat.h"
#endif
#ifdef YPR0N_BACKGROUND_CHECK
#include "button.h"
#endif
#include "file_internal.h"
#include "fileobj_mgr.h"
#include "guarded_writes.h"
#include "ramlog.h"
#include "blackbox-ypr0n.h"
#include "sd-target.h"
#include "sd-guard-internal.h"

#ifdef HAVE_GUARDED_WRITES

struct sdguard_state sdg;

/* what is on the card, and what is written */
uint8_t sdg_card_buf[SECTOR] CACHEALIGN_ATTR;
uint8_t sdg_out_buf[SECTOR] CACHEALIGN_ATTR;
uint8_t sdg_check_buf[SECTOR] CACHEALIGN_ATTR;

#ifdef YPR0N_USB_HW
bool sdg_again;                 /* after USB */
#endif

/** The switch **/

#ifdef YPR0N_BACKGROUND_CHECK
/*
 * CHECKING (g.pending) lasts from sdguard_begin() until the check thread says
 * yes or no. During it nothing but the check itself writes: sdguard_on() waits
 * for it, and sdguard_on_nowait() and sdguard_write() say no. One lock order,
 * see sdguard_on(): who holds a lock which the check thread needs never waits.
 */

/* In a thread, with interrupts on: only there may one wait */
static bool may_wait(void)
{
    unsigned long cpsr;
    asm volatile ("mrs %0, cpsr" : "=r"(cpsr));
    return (cpsr & 0x9f) == 0x1f;
}

/* No more writing this start: the check took too long, or was stopped */
void sdg_abandon(const char *reason)
{
    if (sdg.dead)
        return;
    sdg.dead = true;
    sdg.reason = reason;
    sdg.pending = false;
    ramlog_printf("writing off: %s", reason);
    sdguard_stopped();
}

/* Waits until the check is done: `ticks` at most, 0 for as long as it takes,
 * and never past check_end, where the guard is turned off */
static void wait_check(long ticks, void *caller)
{
    long end = current_tick + ticks;
    long from = current_tick;

    sdg.polite = false;               /* somebody needs the answer now */

    while (sdg.pending && !sdg.dead)
    {
        if (TIME_AFTER(current_tick, sdg.check_end))
        {
            sdg_abandon("the check took too long");
            break;
        }
        if (ticks && TIME_AFTER(current_tick, end))
            break;
        /* It waits, it does not hang. (The check thread never feeds.) */
        if (thread_self() == sdg.main && (current_tick - from) % HZ == 0)
            wdt_work();
        sleep(1);
    }
    if (current_tick - from > HZ / 10)
    {
        struct thread_debug_info di;

        di.name[0] = 0;
        thread_get_debug_info(thread_self(), &di);
        ramlog_printf("check: %s waited %d ms for it, asked at %08lx",
                      thread_self() == sdg.main ? "main" : di.name,
                      (int)((current_tick - from) * 1000 / HZ),
                      (unsigned long)caller);
    }
}

/* The memory goes back, from the main thread and only then: nothing may be
 * halfway in a core_alloc() (a move or shrink callback can wait) */
static void reclaim(void)
{
    if (!sdg.finished || sdg.freed || thread_self() != sdg.main || core_alloc_busy())
        return;
    sdg.freed = true;
    sdg_free_mem(!on_now());
}

void sdguard_reclaim(void)
{
    reclaim();
}
#endif

/* The real answer. During CHECKING it waits for the check, 20 s at most, and
 * so must not be asked by a thread which holds a lock that the check needs:
 * the disk cache lock (fat_guard_started() takes it), g.lock and the card's
 * lock (the check reads and writes the card). Those ask sdguard_on_nowait().
 * Where nothing may wait (interrupts, panics) it says false. */
bool sdguard_on(void)
{
#ifndef YPR0N_BACKGROUND_CHECK
    return sdg.on && !sdg.dead;
#else
    if (sdg.pending && !is_checker())
    {
        if (!may_wait())
            return false;
        wait_check(0, __builtin_return_address(0));
    }
    if (sdg.finished && !sdg.freed)
        reclaim();
    return on_now();
#endif
}

#ifdef YPR0N_BACKGROUND_CHECK
/* For file.c and dir.c: wait before the file system lock is taken, and say
 * for what, so that a start which waits can be understood */
void sdguard_wait_for(const char *what)
{
    if (sdg.pending && !sdg.dead && !is_checker() && may_wait())
    {
        ramlog_printf("check: a change of %s waits", what ? what : "?");
        wait_check(0, __builtin_return_address(0));
    }
}

/* Never waits. During CHECKING only the check itself gets true. */
bool sdguard_on_nowait(void)
{
    return writing_ok();
}
#endif

void sdguard_kill(void)
{
    sdg.dead = true;
}

void sdguard_stop(const char *reason)
{
#ifdef YPR0N_BACKGROUND_CHECK
    /* the card is gone while the check reads it: that is the end of it */
    if (sdg.pending && !sdg.on)
    {
        sdg_abandon(reason);
        return;
    }
#endif
    if (!sdg.on)
        return;

    sdg.on = false;
    sdg.reason = reason;
    ramlog_printf("writing off: %s", reason);
    sdguard_stopped();
}

const char * sdguard_stop_reason(void)
{
#ifdef YPR0N_BACKGROUND_CHECK
    if (sdg.pending && !sdg.dead && !is_checker() && may_wait())
        wait_check(0, __builtin_return_address(0));
#endif
    return sdg.reason;
}

bool sdguard_is_root(long cluster)
{
    return cluster && ((uint32_t)cluster == sdg.roots[0] ||
                       (uint32_t)cluster == sdg.roots[1]);
}

const struct sdguard_layout * sdguard_get_layout(void)
{
    return &sdg.l;
}

uint32_t sdguard_free_clusters(void)
{
    return sdg.free;
}

static int write_locked(uint32_t start, int count, const void *buf)
{
    const enum kind kind = sdg_classify(start, count);
    const bool system = kind != DATA;

    if (kind != REFUSED && system)
    {
        /* a copy, so that what is checked is what is written */
        memcpy(sdg_out_buf, buf, SECTOR);
        buf = sdg_out_buf;
    }

    if (kind == REFUSED || (system ? !sdg_change_ok(kind, start)
                                   : !sdg_free_on_card(start, count)))
    {
        sdguard_stop("a write was refused");
        return -1;
    }

    for (int i = 0; i < TRIES && on_now(); i++)
    {
        /* each may take 10 s with a card that stays busy */
        sdguard_progress();
        int rc = sd_write_guarded(start, count, buf);
        if (rc == SDGUARD_GIVE_UP)
            break;
        if (rc)
            continue;
        if (system && (card_read(start, 1, sdg_check_buf) ||
                       memcmp(sdg_check_buf, buf, SECTOR)))
            continue;

        if (kind == FAT_1)
            sdg_fat_written(start - sdg.l.start - sdg.l.fat, sdg_out_buf, sdg_card_buf);
        return 0;
    }

    /* sdguard_start() has more ways to try */
    if (!sdg.checking)
        sdguard_stop(not_taken);
    return -1;
}

#ifdef YPR0N_USB_HW
static int write_for_pc(uint32_t start, int count, const void *buf)
{
    int rc = -1;

#ifdef YPR0N_USB_READONLY
    return -1;      /* the PC was told so, see sd_readonly() */
#endif
    if (thread_self() != sdg.lent_to)
        return -1;

    mutex_lock(&sdg.lock);
    while (sdg.hold && on_now())
        sleep(1);
    sdg.busy = true;
    for (int i = 0; i < TRIES && rc && rc != SDGUARD_GIVE_UP && on_now(); i++)
    {
        sdg.wrote = true;
        rc = sd_write_guarded(start, count, buf);
    }
    sdg.busy = false;
    mutex_unlock(&sdg.lock);
    return rc ? -1 : 0;
}
#endif

int sdguard_write(uint32_t start, int count, const void *buf)
{
    if (!sdguard_on())
        return -1;
#ifdef YPR0N_USB_HW
    if (sdg.lent_to)
        return write_for_pc(start, count, buf);
#endif

    mutex_lock(&sdg.lock);
    while ((sdg.hold || sdg.paused) && on_now())
        sleep(1);
    sdg.busy = true;
    int rc = writing_ok() ? write_locked(start, count, buf) : -1;
    sdg.busy = false;
    mutex_unlock(&sdg.lock);
    return rc;
}

/** Sleep, restart and power off **/

static bool add_sector(uint32_t sector, uint32_t *crc)
{
    if (card_read(sector, 1, sdg_card_buf))
        return false;
    *crc = crc_32r(sdg_card_buf, SECTOR, *crc);
    return true;
}

/* Of all that write_locked() relies on: the layout, the FAT sectors of our
 * clusters, in both copies, and the start of each part of our folders */
static bool fingerprint(uint32_t *crc)
{
    const struct sdguard_layout *l = &sdg.l;

    *crc = ~0u;
    if (!add_sector(0, crc) || !add_sector(l->start, crc) ||
        !add_sector(l->start + l->fsinfo, crc))
        return false;

    for (uint32_t s = 0; s < l->fat_sectors; s++)
    {
        const uint32_t first = s * FAT_ENTRIES;
        bool ours = false;

        for (uint32_t c = first; c < MIN(first + FAT_ENTRIES, l->clusters + 2); c++)
        {
            if (!get(OURS, c))
                continue;
            ours = true;
            if (get(DIRS, c) && !add_sector(cluster_sector(c), crc))
                return false;
        }
        if (ours && (!add_sector(l->start + l->fat + s, crc) ||
                     !add_sector(l->start + l->fat + l->fat_sectors + s, crc)))
            return false;
    }
    return true;
}

/* With the file system locked: nobody is in the middle of a change. True if
 * no file is half written either; then writing is paused. */
static bool settle(void)
{
    file_internal_lock_WRITER();
    dc_lock_cache();
    dc_commit_all(IF_MV(SDGUARD_VOLUME));
    dc_unlock_cache();
    bool done = !fileobj_mgr_writers(IF_MV(SDGUARD_VOLUME));
    if (done)
        sdg.paused = true;
    file_internal_unlock_WRITER();
    return done;
}

bool sdguard_pause(void)
{
    long end = current_tick + 5*HZ;

    if (!sdguard_on())
        return true;
#ifdef YPR0N_USB_HW
    if (sdg.lent_to)
        return true;        /* nothing of ours waits */
#endif

    box_text("guard: pause");
    call_storage_idle_notifys(true);
    box_text("guard: settle");
    while (!settle())
    {
        if (TIME_AFTER(current_tick, end))
            return false;
        sleep(HZ/20);
    }

    box_text("guard: print");
    if (on_now() && !fingerprint(&sdg.print))
        sdguard_stop(reading);
    box_text("guard: paused");
    return true;
}

void sdguard_resume(bool same_card)
{
    uint32_t now;

    if (!same_card || (sdg.paused && on_now() &&
                       (!fingerprint(&now) || now != sdg.print)))
        sdguard_stop("the card was changed during the sleep");
    sdg.paused = false;
}

bool sdguard_hold(bool hold)
{
    sdg.hold = hold;
    return sdg.busy && on_now();
}

void sdguard_finish(void)
{
    unsigned long cpsr;
    asm volatile ("mrs %0, cpsr" : "=r"(cpsr));

    /* In a thread, with interrupts on. During CHECKING g.on is set from the
     * first write of the check on (run_check()), so this holds the check's
     * own write (test sectors, copy_fat_sector(), drop_twin(); each is one
     * sdguard_write()) and waits up to 5 s for the one under way. g.dead
     * then stops any new one. Before its first write the check only reads. */
    if ((cpsr & 0x9f) == 0x1f && on_now())
    {
        sdguard_hold(true);
        for (int i = 0; i < 5*HZ && sdg.busy; i++)
            sleep(1);
    }
    sdg.dead = true;
}

#ifdef YPR0N_USB_HW
/** Lending the card to a PC **/

void sdguard_lend(void)
{
    if (!sdguard_pause())
        sdguard_stop("a file was open when the PC took the card");
    sdg.wrote = false;
    sdg.lent_to = thread_self();
}

void sdguard_take_back(bool mounted)
{
    uint32_t now;

    if (!sdg.lent_to)
        return;
    sdg.lent_to = 0;

    if (sdguard_on() && !mounted)
        sdguard_stop("the PC changed the card");
    else if (sdguard_on() && !sdg.wrote && fingerprint(&now) && now == sdg.print)
    {
        if (!fat_guard_started())
            sdguard_stop("the card is not what it seemed");
    }
    else if (sdguard_on())
    {
        /* As at the start. The maps are for the card as it was: nobody may
         * write before the new ones are there. */
        const char *why = "allow-writes is gone";
        sdg.on = false;
        sdg.paused = false;
        sdg_again = true;
        if (sdguard_allowed())
            why = sdguard_start();
        sdg_again = false;
        if (!why && !fat_guard_started())
            why = "the card is not what it seemed";
        if (why)
        {
            sdg.on = true;        /* it was until now: says so to everybody */
            sdguard_stop(why);
        }
        else
            ramlog_puts("the card is good after the PC");
    }
    sdg.paused = false;
}
#endif /* YPR0N_USB_HW */

#endif /* HAVE_GUARDED_WRITES */
