/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2006 Jonathan Gordon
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
#include <stdbool.h>
#include "system.h"
#include "ata.h"
#include "ata_idle_notify.h"
#include "kernel.h"
#include "string.h"
#ifdef YPR0N_BACKGROUND_CHECK
#include "guarded_writes.h"
#endif

#if defined(USING_STORAGE_CALLBACK)
static void wrapper(unsigned short id, void *ev_data, void *user_data)
{
    (void)id;
    (void)ev_data;
    void (*func)(void) = user_data;
    func();
}
#endif

#if defined(USING_STORAGE_CALLBACK) && defined(HAVE_GUARDED_WRITES)
/* The power can go at any time and there is no disk to spin up: what waits
   to be saved goes out within seconds, also when nothing is being read */
#define SAVE_WITHIN (5*HZ)
static volatile bool waiting;
static volatile long waiting_since;

void storage_idle_check(void)
{
#ifdef YPR0N_BACKGROUND_CHECK
    /* This is the storage thread: it must not wait for the check of the card.
     * What is waiting stays so, and goes out as soon as writing is on. */
    if (!sdguard_on_nowait())
        return;
#endif
    if (waiting && TIME_AFTER(current_tick, waiting_since + SAVE_WITHIN))
        call_storage_idle_notifys(true);
}

void storage_idle_soon(void)
{
    waiting_since = current_tick - SAVE_WITHIN - 1;
}
#endif

void register_storage_idle_func(void (*function)(void))
{
#if defined(USING_STORAGE_CALLBACK)
#ifdef HAVE_GUARDED_WRITES
    if (!waiting)
    {
        waiting_since = current_tick;
        waiting = true;
    }
#endif
    add_event_ex(DISK_EVENT_SPINUP, true, wrapper, function);
#else
    function(); /* just call the function now */
/* this _may_ cause problems later if the calling function
   sets a variable expecting the callback to unset it, because
   the callback will be run before this function exits, so before the var is set */
#endif
}

#if defined(USING_STORAGE_CALLBACK)
void unregister_storage_idle_func(void (*func)(void), bool run)
{
    remove_event_ex(DISK_EVENT_SPINUP, wrapper, func);

    if (run)
        func();
}

bool call_storage_idle_notifys(bool force)
{
    static int lock_until = 0;

#ifdef YPR0N_BACKGROUND_CHECK
    if (!force && !sdguard_on_nowait())
        return false;   /* the same */
#endif
    if (!force)
    {
        if (TIME_BEFORE(current_tick,lock_until) )
            return false;
    }
    lock_until = current_tick + 30*HZ;

#ifdef HAVE_GUARDED_WRITES
    waiting = false; /* before the calls: one of them may register again */
#endif
    send_event(DISK_EVENT_SPINUP, NULL);

    return true;
}
#endif
