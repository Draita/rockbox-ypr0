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
#ifndef GUARDED_WRITES_H
#define GUARDED_WRITES_H

/*
 * HAVE_GUARDED_WRITES: storage which is read only until sdguard_start() has
 * checked the whole file system, and which then takes writes in a few folders
 * only. See sd-guard.c for the sector side and docs/YPR0-NATIVE.md for all of
 * it. HAVE_READONLY_STORAGE stays defined, for what has to work without
 * writing.
 */

#include "config.h"

#ifdef HAVE_GUARDED_WRITES

#include <stdbool.h>
#include <stdint.h>
#include "mv.h"

/* The only volume which is ever written */
#define SDGUARD_VOLUME  0

struct sdguard_layout
{
    uint32_t start;         /* boot sector, from the start of the card */
    uint32_t fat;           /* these three from the boot sector */
    uint32_t fsinfo;
    uint32_t data;
    uint32_t fat_sectors;   /* of one copy */
    uint32_t cluster_sectors;
    uint32_t clusters;
    uint32_t root;          /* cluster of the root folder */
};

/** The switch **/

/* Check the card and allow writing. NULL, or why not. Once, at start. */
const char * sdguard_start(void);
extern const char sdguard_slow[];   /* the answer after 20 s */
bool sdguard_on(void);
#ifdef YPR0N_BACKGROUND_CHECK
/*
 * The check in the background (-DYPR0N_BACKGROUND_CHECK). In init(), instead
 * of sdguard_start(): sdguard_begin() takes the memory and reads the layout,
 * sdguard_launch() starts the thread. Until it is done (CHECKING) not one
 * sector is written, except by the check itself, and:
 * - sdguard_on(), sdguard_pause(), sdguard_lend() and sdguard_stop_reason()
 *   wait for the end of the check, 20 s at most (then writing is off for this
 *   start). They are for threads which may sleep; elsewhere they say no.
 * - sdguard_on_nowait() never waits: false during CHECKING. For who holds the
 *   disk cache lock, the card's lock or sdguard's own, or is an interrupt.
 * SYS_WRITES_CHECKED comes when it is over; sdguard_reclaim() then gives the
 * memory back, from the main thread. See sd-guard.c.
 */
const char * sdguard_begin(void);
void sdguard_launch(void);
bool sdguard_on_nowait(void);
/* Before taking the file system lock for a change of `what`: waits. */
void sdguard_wait_for(const char *what);
void sdguard_reclaim(void);
/* The thread of the check: it does not feed the watchdog */
bool sdguard_background(void);
/* apps/main.c, for SYS_WRITES_CHECKED in the main thread */
void sdguard_checked(void);
bool sdguard_check_over(void);
/* Until init() is done the check only reads while nobody else does: the theme
 * and the music database come first. Then it reads as fast as it can. */
void sdguard_init_done(void);
/* Reads of the card, counted by the driver: who else is reading? */
extern volatile unsigned long sdguard_reads;
#else
#define sdguard_on_nowait()     sdguard_on()
#endif
/* No more writing until the next start. The first reason is kept. */
void sdguard_stop(const char *reason);
/* As sdguard_stop(), from a panic: no message, no lock */
void sdguard_kill(void);
/* Why writing stopped after sdguard_start() had allowed it, or NULL */
const char * sdguard_stop_reason(void);

/** Sleep, restart and power off **/

/* From a thread. Saves what waits, lets those who are writing finish and starts
 * no write after that: they wait for sdguard_resume(). False if a file stays
 * open for writing for 5 s, then all goes on as before. */
bool sdguard_pause(void);
/* same_card: the driver knows that it is. Then it must look the same as well,
 * or writing is off. */
void sdguard_resume(bool same_card);
/* Last thing before the power goes or the player restarts. From anywhere;
 * a thread waits at most 5 s for the sector which is being written. */
void sdguard_finish(void);
/* From an interrupt: start no more writes. True while one is under way. */
bool sdguard_hold(bool hold);

#ifdef YPR0N_USB_HW
/** Lending the card to a PC. Both from the USB thread. **/

/* Before unmounting: saves what waits. Until sdguard_take_back() all sectors
 * may be written, but only by this thread, and only if sdguard_on(). */
void sdguard_lend(void);
/* After mounting (or if that failed). When the PC wrote something the card is
 * checked as at the start, which takes as long. */
void sdguard_take_back(bool mounted);
/* apps/main.c: is the file there that asks for writing? */
bool sdguard_allowed(void);
#endif

/** For the file system **/

/* Is it the first cluster of a folder whose contents may be changed? */
bool sdguard_is_root(long cluster);
const struct sdguard_layout * sdguard_get_layout(void);
uint32_t sdguard_free_clusters(void);

/** For the storage driver **/

/* The only way to a write: 0 when the sectors are on the card */
int sdguard_write(uint32_t start, int count, const void *buf);
/* 0, negative to try again, SDGUARD_GIVE_UP when that has no use. Only
 * sdguard_write() may call it. */
#define SDGUARD_GIVE_UP (-100)
int sd_write_guarded(uint32_t start, int count, const void *buf);
/* A card is in, it has no write protection. Remembers which card it is. */
bool sd_write_possible(void);

/** For the user interface **/

void sdguard_progress(void);    /* called now and then by sdguard_start() */
void sdguard_stopped(void);     /* called once when writing stops */
/* The database is being built, and got further in the last minute */
bool tagcache_gets_on(void);

#endif /* HAVE_GUARDED_WRITES */
#endif /* GUARDED_WRITES_H */
