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
/* The black box: what all threads do, once a second. From the tick. */

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "thread.h"
#include "blackbox-internal.h"
#include "crash-ypr0n.h"
#include "../../../../kernel/thread-internal.h"

/* Every thread: state, where it is, who called it */
void box_threads(void)
{
    const struct thread_entry *self = __running_self_entry();

    LIVE->threads_time = GPTCNT;
    for (unsigned int i = 0; i < BOX_THREADS; i++)
    {
        volatile struct box_thread *to = &LIVE->threads[i];
        const struct thread_entry *t =
            i < MAXTHREADS ? __thread_slot_entry(i) : NULL;
        uint32_t from[BOX_RETURNS] = { 0 };
        uint32_t sp, pc;

        if (!t || t->state == STATE_KILLED)
        {
            to->used = 0;
            continue;
        }
        if (t == self)
        {
            asm volatile ("mrs r1, cpsr   \n"
                          "cps #0x1f      \n"
                          "mov %0, sp     \n"
                          "msr cpsr_c, r1 \n" : "=r"(sp) : : "r1");
            pc = LIVE->tick_pc;
        }
        else
        {
            sp = t->context.sp;
            pc = t->context.lr;
        }
        crash_returns(sp, from, BOX_RETURNS);
        for (int n = 0; n < BOX_RETURNS; n++)
            to->from[n] = from[n];
        int free = 0;
        while (t->stack && free < 255 && free * 4 < (int)t->stack_size &&
               t->stack[free] == DEADBEEF)
            free++;
        bool ended = false;
        for (int n = 0; n < 8; n++)
        {
            ended = ended || !t->name || !t->name[n];
            to->name[n] = ended ? 0 : t->name[n];
        }
        to->pc = pc;
        to->sp = sp;
        to->state = t->state;
        to->slot = i;
        to->stack_free = free;
        to->used = 1;
    }
}
