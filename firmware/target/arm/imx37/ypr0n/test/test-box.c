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
/* Hangs on purpose, BOX_TEST_AT (20) s after the start, to see if the black box tells where.
 * Only with -DBOX_TEST=n and never on the player: 1 a loop in the main thread,
 * 2 it waits for ever, 3 a loop with interrupts off, 4 an I2C transfer, 5 a
 * command to the card, 6 back from sleep, 7 a loop in an interrupt, 9 the card's
 * data port, 8 a crash (a write to code, the MMU refuses it), 10 a write to a fixed place in free memory, no hang,
 * 11 test-guard.c, no hang, 12 a pause of the CPU when idle, 0 nothing.
 * Only the first session does that; the ones after it switch off after 12 s. */

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "mutex.h"
#include "storage.h"
#include "thread.h"
#include "powermgmt.h"
#include "../blackbox-internal.h"

#ifdef BOX_TEST
#ifndef BOX_TEST_AT
#define BOX_TEST_AT 20
#endif
#define TEST_TICK   (HZ*BOX_TEST_AT)

volatile bool box_test_now;
static struct mutex test_mutex;
static uintptr_t test_stack[256];

static void test_holder(void)
{
    mutex_lock(&test_mutex);
    while (1)
        sleep(HZ*60);
}

static void test_tick(void)
{
    while (box_test_now);
}

void box_test_guard(void);

/* In the main thread, when it waits for a button */
void box_test(void)
{
    static uint8_t sector[512] __attribute__((aligned(32)));
    static bool done;

    if (box_mine() && box_mine()->head.session > 1)
    {
        if (!done && TIME_AFTER(current_tick, HZ*12))
            sys_poweroff();
        done = done || TIME_AFTER(current_tick, HZ*12);
        return;
    }
    if (BOX_TEST == 6)
        box_test_now = true;
    if (done || TIME_BEFORE(current_tick, TEST_TICK))
        return;
    done = box_test_now = true;
#if BOX_TEST == 11
    box_test_guard();
    return;
#endif

    switch (BOX_TEST)
    {
    case 1:
        while (box_test_now);
        break;
    case 2:
        mutex_init(&test_mutex);
        create_thread(test_holder, test_stack, sizeof (test_stack), 0, "holder"
                      IF_PRIO(, PRIORITY_BACKGROUND) IF_COP(, CPU));
        sleep(HZ/2);
        mutex_lock(&test_mutex);
        break;
    case 3:
        disable_irq_save();
        while (box_test_now);
        break;
    case 5: case 9:
        storage_read_sectors(IF_MD(0,) 12345, 1, sector);
        break;
    case 7:
        tick_add_task(test_tick);
        break;
    case 8:
        *(volatile uint32_t *)box_test = 0;
        break;
    case 10:
        *(volatile uint32_t *)(0x40300000 + NOCACHE_BASE) = 0xdeadc0de;
        break;
    }
}
#endif
