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
 * The internal flash as storage drive 1, for the storage layer. Only in a
 * build with -DYPR0N_FLASH_VOLUME (and YPR0N_FLASH_READ). Every call goes to
 * flash-ypr0n.c, which only reads. Nothing here writes, erases or waits
 * without a limit.
 *
 * The flash is opened (up to 20 s, the controller and the maps) in a thread
 * after the first screen is there, or by the USB cable thread (up to 5 s)
 * before a PC is told of the drives. If that thread fails it tries once more,
 * a minute later, and when the sleep or the cable cut it short as well. Then the storage thread is told that drive 1 came,
 * as for a card. Until then there is no drive 1 and no volume, and when the
 * flash is refused (the reason is in the RAM log) there never is.
 */

#include "config.h"

#ifdef YPR0N_FLASH_VOLUME

#include <stdbool.h>
#include <stdint.h>
#include "system.h"
#include "kernel.h"
#include "storage.h"
#include "nand.h"
#include "flash-ypr0n.h"
#include "ftl-ypr0n.h"
#include "nfc-imx37.h"
#include "ramlog.h"

/* One of these at a time: opening, a read, the sleep, the power off */
static struct semaphore nand_free;
static bool held;
static bool cut_short;      /* an opening made room for something else */
static bool locks_ready;
static bool thread_started;
static long opener_stack[0x1000 / sizeof(long)];

/* Opens the flash (it may be open already) and tells the storage thread when
 * this call did it. A USB handover that has the flash first leaves it to the
 * storage layer to mount it when the PC is done. */
static bool open_flash(long ticks)
{
    if (!locks_ready)
        return false;
    bool other = semaphore_wait(&nand_free, 0) != OBJ_WAIT_SUCCEEDED;
    if (other)
    {
        cut_short = true;
        ftl_open_within(ticks);
        if (semaphore_wait(&nand_free, ticks + HZ) != OBJ_WAIT_SUCCEEDED)
            return false;
    }
    /* If the other thread was at it, what that found counts: nobody waits for
     * two of them */
    bool was = flash_ypr0n_sectors() != 0;
    bool ok = was || (!other && flash_ypr0n_open(ticks));
    semaphore_release(&nand_free);
    if (ok && !was)
        queue_broadcast(SYS_HOTSWAP_INSERTED, 1);   /* drive 1 */
    return ok;
}

bool nand_open(void)
{
    return open_flash(FLASH_OPEN_USB);
}

static void opener(void)
{
    sleep(HZ);          /* the first screen and a resumed song go first */
    for (int tries = 0; tries < 2; )
    {
        cut_short = false;
        if (open_flash(FLASH_OPEN_LATER))
            break;
        if (!cut_short)
            tries++;
        sleep(60*HZ);
    }
    thread_exit();
}

/* Once, after the menu is there. Never holds up the start. */
void nand_open_background(void)
{
    if (thread_started || !locks_ready)
        return;
    thread_started = true;
    create_thread(opener, opener_stack, sizeof(opener_stack), 0, "flash open"
                  IF_PRIO(, PRIORITY_BACKGROUND) IF_COP(, CPU));
}

/* Sleep and power off: no read is under way while it is held. A read that
 * comes then waits. False if that isn't so within a second, as when a power off
 * that hangs has it for good and is asked for again. Going on is safe then too:
 * a page is always read as a whole before another thread runs. */
bool nand_hold(bool on)
{
    if (!locks_ready)
        return true;
    if (!on)
    {
        if (held)
        {
            held = false;
            semaphore_release(&nand_free);
        }
        return true;
    }
    if (semaphore_wait(&nand_free, 0) != OBJ_WAIT_SUCCEEDED)
    {
        cut_short = true;
        ftl_open_within(0);     /* opener() does it again later */
        if (semaphore_wait(&nand_free, HZ) != OBJ_WAIT_SUCCEEDED)
            return false;
    }
    return held = true;
}

int nand_init(void)
{
    if (!locks_ready)
    {
        semaphore_init(&nand_free, 1, 1);
        locks_ready = true;
    }
    return 0;           /* the flash opens later, see above */
}

void nand_close(void)
{
    flash_ypr0n_close();
}

void nand_enable(bool on)
{
    (void)on;
}

void nand_spindown(int seconds)
{
    (void)seconds;
}

void nand_sleepnow(void)
{
}

bool nand_disk_is_active(void)
{
    return false;
}

int nand_soft_reset(void)
{
    return 0;
}

int nand_read_sectors(int drive, sector_t start, int count, void *buf)
{
    (void)drive;
    if (start > UINT32_MAX || !locks_ready)
        return -1;
    semaphore_wait(&nand_free, TIMEOUT_BLOCK);
    int rc = flash_ypr0n_read((uint32_t)start, count, buf);
    /* Nothing can be read any more until it is opened again, which the next
     * USB cable does. So the drive goes away, as a card that is taken out. */
    bool gone = rc && nfc_gave_up() && flash_ypr0n_sectors();
    if (gone)
        flash_ypr0n_close();
    semaphore_release(&nand_free);
    if (gone)
    {
        ramlog_puts("flash: no answer, drive taken away");
        queue_broadcast(SYS_HOTSWAP_EXTRACTED, 1);
    }
    return rc;
}

int nand_write_sectors(int drive, sector_t start, int count, const void *buf)
{
    (void)drive;
    if (start > UINT32_MAX)
        return -1;
    return flash_ypr0n_write((uint32_t)start, count, buf);  /* always fails */
}

void nand_spin(void)
{
}

int nand_spinup_time(void)
{
    return 0;
}

long nand_last_disk_activity(void)
{
    return 0;
}

void nand_set_led_enabled(bool enabled)
{
    (void)enabled;
}

void nand_get_info(int drive, struct storage_info *info)
{
    (void)drive;
    flash_ypr0n_get_info(info);
}

bool nand_readonly(int drive)
{
    (void)drive;
    return true;
}

bool nand_present(int drive)
{
    (void)drive;
    return flash_ypr0n_sectors() != 0;
}

int nand_num_drives(int first_drive)
{
    (void)first_drive;
    return 1;
}

int nand_event(long id, intptr_t data)
{
    /* Never idle for the storage thread: it would run the "storage is idle"
     * functions while the card is busy. Only the card says when that is. */
    if (id == Q_STORAGE_TICK)
        STG_EVENT_ASSERT_ACTIVE(STORAGE_NAND_BIT);
    return 0;
}

#endif /* YPR0N_FLASH_VOLUME */
