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

/* Inside sd-guard*.c only: what the files of the guard share. */

#ifndef SD_GUARD_INTERNAL_H
#define SD_GUARD_INTERNAL_H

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
#include "sd-target.h"

#ifdef HAVE_GUARDED_WRITES

#define SECTOR          512
#define ENTRY_MASK      0x0fffffff
#define ENTRY_BAD       0x0ffffff7
#define ENTRY_END       0x0ffffff8
#define FAT_ENTRIES     (SECTOR / 4)
#define SLOTS           (SECTOR / 32)
#define TRIES           3

/* Bitmaps of 1 MB each at most */
#define MAX_CLUSTERS    (8 * 1024 * 1024)
/* Below this the card counts as full */
#define MIN_FREE_KB     2048

/* Sectors read at a time. One command can do 256, but see sound_start() */
#ifdef YPR0N_FAST_START
#define FAT_CHUNK       256
#else
#define FAT_CHUNK       64
#endif
#define CHAIN_CHUNK     8

#define ATTR_DIR        0x10
#define ATTR_VOLID      0x08
#define ATTR_LFN        0x0f

enum { USED, OURS, DIRS, REFS, TODO, NUM_MAPS };
#define KEPT_MAPS       REFS

struct sdguard_state
{
    volatile bool on;
    volatile bool dead;
    /* Start no write now. Two, as each has its own owner: */
    volatile bool hold;     /* sdguard_hold() and sdguard_finish() */
    volatile bool paused;   /* sdguard_pause() until sdguard_resume() */
    volatile bool busy;     /* one is under way */
    uint32_t print;         /* fingerprint() before the pause */
    bool checking;
#ifdef YPR0N_BACKGROUND_CHECK
    volatile bool pending;  /* CHECKING: the check in the background is not done */
    volatile bool polite;   /* init() is not done: others read first */
    volatile bool finished; /* the check thread is done with its memory */
    bool freed;             /* and the main thread has taken it back */
    bool threaded;          /* the check runs in its own thread */
    unsigned int checker;   /* that thread, 0 before it starts */
    unsigned int main;      /* the thread of sdguard_begin(), which frees */
    long check_end;        /* CHECKING for longer than this: the guard is off */
#endif
    const char *reason;
    struct sdguard_layout l;
    uint32_t free;
    uint32_t roots[2];
    uint32_t *map[NUM_MAPS];
    struct mutex lock;
#ifdef YPR0N_USB_HW
    bool wrote;             /* the PC has, so what is known is worth nothing */
    unsigned int lent_to;   /* the thread that writes for it, 0: not lent */
#endif
};

extern struct sdguard_state sdg;
extern uint8_t sdg_card_buf[SECTOR] CACHEALIGN_ATTR;
extern uint8_t sdg_out_buf[SECTOR] CACHEALIGN_ATTR;
extern uint8_t sdg_check_buf[SECTOR] CACHEALIGN_ATTR;

/* Every read here is of the card, which is drive 0 (SDGUARD_VOLUME) also when
 * internal storage is drive 1 */
#define card_read(start, count, buf) \
    storage_read_sectors(IF_MD(0,) (start), (count), (buf))

static const char reading[] = "the card can not be read";
static const char not_taken[] = "the card did not take a write";
static const char broken[] = "the file system has errors";
static const char unclean[] = "the card was not removed safely";
static const char other_fs[] = "the card is not plain FAT32";

/* The memory of the check, sd-guard-check.c: the work area, and the one
 * entry that is there twice after a power cut */
struct sdg_twin
{
    uint32_t cluster, size;
    int count;
};
extern uint8_t *sdg_chunk;          /* 2 * FAT_CHUNK sectors */
extern struct sdg_twin sdg_twice;

#ifdef YPR0N_USB_HW
extern bool sdg_again;              /* after USB */
#else
enum { sdg_again = false };
#endif

static inline bool get(int map, uint32_t c)
{
    return (sdg.map[map][c >> 5] >> (c & 31)) & 1;
}

static inline void set(int map, uint32_t c, bool on)
{
    if (on)
        sdg.map[map][c >> 5] |= 1u << (c & 31);
    else
        sdg.map[map][c >> 5] &= ~(1u << (c & 31));
}

static inline uint32_t le16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static inline uint32_t le32(const uint8_t *p)
{
    return le16(p) | (le16(p + 2) << 16);
}

static inline bool in_range(uint32_t c)
{
    return c >= 2 && c < sdg.l.clusters + 2;
}

static inline uint32_t cluster_sector(uint32_t c)
{
    return sdg.l.start + sdg.l.data + (c - 2) * sdg.l.cluster_sectors;
}

static inline uint32_t slot_cluster(const uint8_t *e)
{
    return (le16(e + 20) << 16) | le16(e + 26);
}

/* A folder entry, in one of the buffers here */
static inline bool slot_is_zero(const uint8_t *e)
{
    const uint32_t *p = (const uint32_t *)(const void *)e;
    return !(p[0] | p[1] | p[2] | p[3] | p[4] | p[5] | p[6] | p[7]);
}

static inline bool is_dot(const uint8_t *e)
{
    return !memcmp(e, ".          ", 11) || !memcmp(e, "..         ", 11);
}

#ifdef YPR0N_BACKGROUND_CHECK
static inline bool on_now(void)
{
    return sdg.on && !sdg.dead;
}

static inline bool is_checker(void)
{
    return sdg.checker && thread_self() == sdg.checker;
}

#define writing_ok()    (on_now() && (!sdg.pending || is_checker()))
#else
#define on_now()        sdguard_on()
#define writing_ok()    sdguard_on()
#endif

enum kind { REFUSED, DATA, FOLDER, FAT_1, FAT_2, INFO };

/* sd-guard-rules.c: may this be written? */
bool sdg_slot_is_sane(const uint8_t *e);
void sdg_fat_written(uint32_t sector, const uint8_t *new, const uint8_t *old);
enum kind sdg_classify(uint32_t start, uint32_t count);
bool sdg_free_on_card(uint32_t start, uint32_t count);
bool sdg_change_ok(enum kind kind, uint32_t start);

/* sd-guard-check.c: the check at the start */
uint32_t sdg_next_of(uint32_t c);
const char * sdg_check_folder(uint32_t c, int *twins, uint32_t *sector, int *slot);
#ifdef YPR0N_BACKGROUND_CHECK
int sdg_check_read(uint32_t sector, uint32_t n, void *buf);
void sdg_free_mem(bool all);
/* sd-guard.c */
void sdg_abandon(const char *reason);
#endif

/* Each read that stalls is done again and then goes well, so without a limit
 * for all of it the check of a card that stalls often takes minutes */
#define CHECK_TICKS     (20 * HZ)
extern const char sdguard_slow[];   /* the answer after 20 s */
extern long sdg_slow_end;
static inline bool sdg_too_slow(void)
{
    return TIME_AFTER(current_tick, sdg_slow_end);
}

/* sd-guard-way.c: the test writes, and the two repairs */
const char * sdg_find_way(uint32_t differs);
const char * sdg_copy_fat_sector(uint32_t s);
const char * sdg_drop_twin(void);

#endif /* HAVE_GUARDED_WRITES */
#endif /* SD_GUARD_INTERNAL_H */
