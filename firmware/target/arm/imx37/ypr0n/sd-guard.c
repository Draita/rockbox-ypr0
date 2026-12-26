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
 * /.rocknative or /Playlists or of anything in them. From then on, for each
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
#ifdef YPR0N_USB_HW
#include "fat.h"
#include "thread.h"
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

static struct
{
    volatile bool on;
    volatile bool dead;
    /* Start no write now. Two, as each has its own owner: */
    volatile bool hold;     /* sdguard_hold() and sdguard_finish() */
    volatile bool paused;   /* sdguard_pause() until sdguard_resume() */
    volatile bool busy;     /* one is under way */
    uint32_t print;         /* fingerprint() before the pause */
    bool checking;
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
} g;

static const char reading[] = "the card can not be read";
static const char not_taken[] = "the card did not take a write";

/* what is on the card, and what is written */
static uint8_t card_buf[SECTOR] CACHEALIGN_ATTR;
static uint8_t out_buf[SECTOR] CACHEALIGN_ATTR;
static uint8_t check_buf[SECTOR] CACHEALIGN_ATTR;

static inline bool get(int map, uint32_t c)
{
    return (g.map[map][c >> 5] >> (c & 31)) & 1;
}

static inline void set(int map, uint32_t c, bool on)
{
    if (on)
        g.map[map][c >> 5] |= 1u << (c & 31);
    else
        g.map[map][c >> 5] &= ~(1u << (c & 31));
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
    return c >= 2 && c < g.l.clusters + 2;
}

static uint32_t cluster_sector(uint32_t c)
{
    return g.l.start + g.l.data + (c - 2) * g.l.cluster_sectors;
}

static uint32_t slot_cluster(const uint8_t *e)
{
    return (le16(e + 20) << 16) | le16(e + 26);
}

/* A folder entry, in one of the buffers here */
static bool slot_is_zero(const uint8_t *e)
{
    const uint32_t *p = (const uint32_t *)(const void *)e;
    return !(p[0] | p[1] | p[2] | p[3] | p[4] | p[5] | p[6] | p[7]);
}

static bool is_dot(const uint8_t *e)
{
    return !memcmp(e, ".          ", 11) || !memcmp(e, "..         ", 11);
}

/** The switch **/

bool sdguard_on(void)
{
    return g.on && !g.dead;
}

void sdguard_kill(void)
{
    g.dead = true;
}

void sdguard_stop(const char *reason)
{
    if (!g.on)
        return;

    g.on = false;
    g.reason = reason;
    ramlog_printf("writing off: %s", reason);
    sdguard_stopped();
}

const char * sdguard_stop_reason(void)
{
    return g.reason;
}

bool sdguard_is_root(long cluster)
{
    return cluster && ((uint32_t)cluster == g.roots[0] ||
                       (uint32_t)cluster == g.roots[1]);
}

const struct sdguard_layout * sdguard_get_layout(void)
{
    return &g.l;
}

uint32_t sdguard_free_clusters(void)
{
    return g.free;
}

/** What may be in a folder **/

/* A slot in use, short or long name */
static bool slot_is_sane(const uint8_t *e)
{
    if (e[11] == ATTR_LFN)
    {
        int order = e[0] & ~0x40;
        return order >= 1 && order <= 20 && e[12] == 0 && le16(e + 26) == 0;
    }

    if (e[11] & (0xc0 | ATTR_VOLID))
        return false;
    for (int i = 0; i < 11; i++)
        if (e[i] < 0x20 && !(i == 0 && e[0] == 0x05))
            return false;

    uint32_t c = slot_cluster(e);
    if (e[11] & ATTR_DIR)
        return le32(e + 28) == 0 && (c != 0 || is_dot(e));
    return c != 0 || le32(e + 28) == 0;
}

/* A cluster which is about to become (part of) a folder: is there nothing in
 * it that is no folder entry, or that leads to somewhere else? */
static bool new_dir_is_sane(uint32_t c, bool first)
{
    bool end = false;

    for (uint32_t s = 0; s < g.l.cluster_sectors; s++)
    {
        if (storage_read_sectors(cluster_sector(c) + s, 1, check_buf))
            return false;

        if (first && s == 0 &&
            (memcmp(check_buf, ".          ", 11) ||
             slot_cluster(check_buf) != c ||
             memcmp(check_buf + 32, "..         ", 11)))
            return false;

        for (int i = 0; i < SLOTS; i++)
        {
            const uint8_t *e = check_buf + i * 32;
            if (end || e[0] == 0)
            {
                end = true;
                if (!slot_is_zero(e))
                    return false;
                continue;
            }
            if (e[0] == 0xe5)
                continue;
            if (!slot_is_sane(e))
                return false;
            if (e[11] == ATTR_LFN)
                continue;

            uint32_t to = slot_cluster(e);
            if (to && to != c && !(in_range(to) && get(OURS, to)))
                return false;
        }
    }

    return true;
}

/* A sector of one of our folders */
static bool dir_write_ok(const uint8_t *new, const uint8_t *old)
{
    for (int i = 0; i < SLOTS; i++, new += 32, old += 32)
    {
        if (!memcmp(new, old, 32))
            continue;

        if (new[0] == 0)
            return false;       /* it would hide what comes after it */

        if (new[0] == 0xe5)
        {
            /* what else is in a free slot means nothing: it may have been
             * taken and freed again since the last write */
            if (is_dot(old))
                return false;
            continue;
        }

        if (!slot_is_sane(new) || is_dot(new) || is_dot(old))
            return false;
        if (new[11] == ATTR_LFN)
            continue;

        uint32_t c = slot_cluster(new);
        if (c == 0)
            continue;
        if (!in_range(c) || !get(OURS, c) || sdguard_is_root(c))
            return false;

        if (!(new[11] & ATTR_DIR))
        {
            if (get(DIRS, c))
                return false;
        }
        else if (!get(DIRS, c))
        {
            if (!new_dir_is_sane(c, true))
                return false;
            set(DIRS, c, true);
        }
    }

    return true;
}

/** The FAT **/

static bool fat_write_ok(uint32_t sector, const uint8_t *new, const uint8_t *old)
{
    const uint32_t first = sector * FAT_ENTRIES;

    for (int i = 0; i < FAT_ENTRIES; i++)
    {
        uint32_t c = first + i;
        uint32_t o = le32(old + i * 4), n = le32(new + i * 4);

        if (o == n)
            continue;
        if (!in_range(c) || ((o ^ n) & ~ENTRY_MASK))
            return false;

        o &= ENTRY_MASK;
        n &= ENTRY_MASK;
        if (get(USED, c) != (o != 0) || (o && !get(OURS, c)))
            return false;
        if (o == ENTRY_BAD)
            return false;
        if (n == 0 || n >= ENTRY_END)
            continue;

        /* it leads to another cluster, which must be on the card already or
         * come with this very sector */
        if (!in_range(n) || n == c)
            return false;
        if (n / FAT_ENTRIES == sector)
        {
            int k = n % FAT_ENTRIES;
            if (!(le32(new + k * 4) & ENTRY_MASK))
                return false;
            if (get(USED, n) && !get(OURS, n))
                return false;
        }
        else if (!get(OURS, n))
            return false;

        if (get(DIRS, c) && !get(DIRS, n) && !new_dir_is_sane(n, false))
            return false;
    }

    return true;
}

static void fat_written(uint32_t sector, const uint8_t *new, const uint8_t *old)
{
    for (int i = 0; i < FAT_ENTRIES; i++)
    {
        uint32_t c = sector * FAT_ENTRIES + i;
        uint32_t o = le32(old + i * 4) & ENTRY_MASK;
        uint32_t n = le32(new + i * 4) & ENTRY_MASK;

        if (o == n)
            continue;

        set(USED, c, n != 0);
        set(OURS, c, n != 0);
        if (n == 0)
        {
            set(DIRS, c, false);
            g.free++;
        }
        else if (o == 0)
            g.free--;
    }

    /* after the loop above, it may have met the new cluster later */
    for (int i = 0; i < FAT_ENTRIES; i++)
    {
        uint32_t c = sector * FAT_ENTRIES + i;
        uint32_t n = le32(new + i * 4) & ENTRY_MASK;
        if (in_range(c) && n && n < ENTRY_BAD && get(DIRS, c))
            set(DIRS, n, true);
    }
}

/** Writing **/

enum kind { REFUSED, DATA, FOLDER, FAT_1, FAT_2, INFO };

static enum kind classify(uint32_t start, uint32_t count)
{
    const struct sdguard_layout *l = &g.l;

    if (count < 1 || start < l->start || start + count < start)
        return REFUSED;
    start -= l->start;

    if (start >= l->data)
    {
        uint32_t first = (start - l->data) / l->cluster_sectors + 2;
        uint32_t last = (start - l->data + count - 1) / l->cluster_sectors + 2;
        enum kind kind = DATA;

        for (uint32_t c = first; c <= last; c++)
        {
            if (!in_range(c) || (get(USED, c) && !get(OURS, c)))
                return REFUSED;
            if (get(DIRS, c))
                kind = FOLDER;
        }
        return kind == FOLDER && count != 1 ? REFUSED : kind;
    }

    if (count != 1)
        return REFUSED;
    if (start == l->fsinfo)
        return INFO;
    if (start >= l->fat && start < l->fat + l->fat_sectors)
        return FAT_1;
    if (start >= l->fat + l->fat_sectors && start < l->fat + 2 * l->fat_sectors)
        return FAT_2;
    return REFUSED;
}

/* The map says that a cluster is free. Ask the card too, before what may be
 * there is gone. */
static bool free_on_card(uint32_t start, uint32_t count)
{
    static uint8_t buf[SECTOR] CACHEALIGN_ATTR;
    const uint32_t first = (start - g.l.start - g.l.data) / g.l.cluster_sectors + 2;
    const uint32_t last = (start - g.l.start - g.l.data + count - 1) /
                          g.l.cluster_sectors + 2;
    uint32_t sector = ~0u;

    for (uint32_t c = first; c <= last; c++)
    {
        if (get(USED, c))
            continue;
        if (sector != c / FAT_ENTRIES)
        {
            sector = c / FAT_ENTRIES;
            if (storage_read_sectors(g.l.start + g.l.fat + sector, 1, buf))
                return false;
        }
        if (le32(buf + c % FAT_ENTRIES * 4) & ENTRY_MASK)
            return false;
    }
    return true;
}

/* Is this change of one of the file system's own sectors all right? */
static bool change_ok(enum kind kind, uint32_t start)
{
    if (storage_read_sectors(start, 1, card_buf))
        return false;

    switch (kind)
    {
    case FOLDER:
        return dir_write_ok(out_buf, card_buf);
    case FAT_1:
        /* last: everybody reads this one, so the other has to be good */
        return !storage_read_sectors(start + g.l.fat_sectors, 1, check_buf) &&
               !memcmp(check_buf, out_buf, SECTOR) &&
               fat_write_ok(start - g.l.start - g.l.fat, out_buf, card_buf);
    case FAT_2:
        /* what the first one holds: the repair at the start. Otherwise both
         * must be the same still. */
        if (storage_read_sectors(start - g.l.fat_sectors, 1, check_buf))
            return false;
        return !memcmp(check_buf, out_buf, SECTOR) ||
               (!memcmp(check_buf, card_buf, SECTOR) &&
                fat_write_ok(start - g.l.start - g.l.fat - g.l.fat_sectors,
                             out_buf, card_buf));
    case INFO:
        return !memcmp(card_buf, out_buf, 488) &&
               !memcmp(card_buf + 496, out_buf + 496, SECTOR - 496);
    default:
        return false;
    }
}

static int write_locked(uint32_t start, int count, const void *buf)
{
    const enum kind kind = classify(start, count);
    const bool system = kind != DATA;

    if (kind != REFUSED && system)
    {
        /* a copy, so that what is checked is what is written */
        memcpy(out_buf, buf, SECTOR);
        buf = out_buf;
    }

    if (kind == REFUSED || (system ? !change_ok(kind, start)
                                   : !free_on_card(start, count)))
    {
        sdguard_stop("a write was refused");
        return -1;
    }

    for (int i = 0; i < TRIES && sdguard_on(); i++)
    {
        /* each may take 10 s with a card that stays busy */
        sdguard_progress();
        int rc = sd_write_guarded(start, count, buf);
        if (rc == SDGUARD_GIVE_UP)
            break;
        if (rc)
            continue;
        if (system && (storage_read_sectors(start, 1, check_buf) ||
                       memcmp(check_buf, buf, SECTOR)))
            continue;

        if (kind == FAT_1)
            fat_written(start - g.l.start - g.l.fat, out_buf, card_buf);
        return 0;
    }

    /* sdguard_start() has more ways to try */
    if (!g.checking)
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
    if (thread_self() != g.lent_to)
        return -1;

    mutex_lock(&g.lock);
    while (g.hold && sdguard_on())
        sleep(1);
    g.busy = true;
    for (int i = 0; i < TRIES && rc && rc != SDGUARD_GIVE_UP && sdguard_on(); i++)
    {
        g.wrote = true;
        rc = sd_write_guarded(start, count, buf);
    }
    g.busy = false;
    mutex_unlock(&g.lock);
    return rc ? -1 : 0;
}
#endif

int sdguard_write(uint32_t start, int count, const void *buf)
{
    if (!sdguard_on())
        return -1;
#ifdef YPR0N_USB_HW
    if (g.lent_to)
        return write_for_pc(start, count, buf);
#endif

    mutex_lock(&g.lock);
    while ((g.hold || g.paused) && sdguard_on())
        sleep(1);
    g.busy = true;
    int rc = sdguard_on() ? write_locked(start, count, buf) : -1;
    g.busy = false;
    mutex_unlock(&g.lock);
    return rc;
}

/** Sleep, restart and power off **/

static bool add_sector(uint32_t sector, uint32_t *crc)
{
    if (storage_read_sectors(sector, 1, card_buf))
        return false;
    *crc = crc_32r(card_buf, SECTOR, *crc);
    return true;
}

/* Of all that write_locked() relies on: the layout, the FAT sectors of our
 * clusters, in both copies, and the start of each part of our folders */
static bool fingerprint(uint32_t *crc)
{
    const struct sdguard_layout *l = &g.l;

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
        g.paused = true;
    file_internal_unlock_WRITER();
    return done;
}

bool sdguard_pause(void)
{
    long end = current_tick + 5*HZ;

    if (!sdguard_on())
        return true;
#ifdef YPR0N_USB_HW
    if (g.lent_to)
        return true;        /* nothing of ours waits */
#endif

    call_storage_idle_notifys(true);
    while (!settle())
    {
        if (TIME_AFTER(current_tick, end))
            return false;
        sleep(HZ/20);
    }

    if (sdguard_on() && !fingerprint(&g.print))
        sdguard_stop(reading);
    return true;
}

void sdguard_resume(bool same_card)
{
    uint32_t now;

    if (!same_card || (g.paused && sdguard_on() &&
                       (!fingerprint(&now) || now != g.print)))
        sdguard_stop("the card was changed during the sleep");
    g.paused = false;
}

bool sdguard_hold(bool hold)
{
    g.hold = hold;
    return g.busy && sdguard_on();
}

void sdguard_finish(void)
{
    unsigned long cpsr;
    asm volatile ("mrs %0, cpsr" : "=r"(cpsr));

    /* in a thread, with interrupts on */
    if ((cpsr & 0x9f) == 0x1f && sdguard_on())
    {
        sdguard_hold(true);
        for (int i = 0; i < 5*HZ && g.busy; i++)
            sleep(1);
    }
    g.dead = true;
}

/** The check at the start **/

static uint8_t *chunk;          /* 2 * FAT_CHUNK sectors */
static uint32_t chain_at;       /* first FAT sector in chain_buf */
static uint8_t *chain_buf;
static uint32_t *whole_fat;     /* the first FAT as check_fats() read it, or
                                   NULL if there is no memory for it */

static struct
{
    uint32_t cluster, size;
    int count;
} twice;

static const char broken[] = "the file system has errors";
static const char unclean[] = "the card was not removed safely";
static const char other_fs[] = "the card is not plain FAT32";

/* Each read that stalls is done again and then goes well, so without a limit
 * for all of it the check of a card that stalls often takes minutes */
#define CHECK_TICKS     (20 * HZ)
const char sdguard_slow[] = "the card answers slowly";
static long check_end;

static bool too_slow(void)
{
    return TIME_AFTER(current_tick, check_end);
}

/* What the FAT says about a cluster, 0 if it can not be read */
static uint32_t next_of(uint32_t c)
{
    if (whole_fat)
        return letoh32(whole_fat[c]) & ENTRY_MASK;

    uint32_t sector = c / FAT_ENTRIES;
    if (too_slow())
        return 0;
    if (sector < chain_at || sector >= chain_at + CHAIN_CHUNK)
    {
        chain_at = MIN(sector, g.l.fat_sectors - CHAIN_CHUNK);
        if (storage_read_sectors(g.l.start + g.l.fat + chain_at, CHAIN_CHUNK,
                                 chain_buf))
        {
            chain_at = ~0u - CHAIN_CHUNK;
            return 0;
        }
    }
    return le32(chain_buf + c * 4 - chain_at * SECTOR) & ENTRY_MASK;
}

static const char * read_layout(void)
{
    struct sdguard_layout *l = &g.l;
    uint8_t *b = card_buf;

    if (storage_read_sectors(0, 1, b))
        return reading;
    if (le16(b + 510) != 0xaa55)
        return other_fs;

    uint32_t limit = 0;
    memset(l, 0, sizeof(*l));
    if (memcmp(b + 82, "FAT32   ", 8))
    {
        const uint8_t *p = b + 446;
        uint32_t type = p[4];

        if ((p[0] & 0x7f) || (type != 0x0b && type != 0x0c))
            return other_fs;
        l->start = le32(p + 8);
        limit = le32(p + 12);
        /* no other partition may overlap */
        for (int i = 1; i < 4; i++)
        {
            const uint8_t *q = p + i * 16;
            if (q[4] && le32(q + 12) && le32(q + 8) < l->start + limit &&
                l->start < le32(q + 8) + le32(q + 12))
                return broken;
        }
        if (!l->start || l->start + limit < limit)
            return broken;
        if (storage_read_sectors(l->start, 1, b))
            return reading;
    }

    uint32_t total = le32(b + 32);
    uint32_t reserved = le16(b + 14);
    l->fat = reserved;
    l->fsinfo = le16(b + 48);
    l->fat_sectors = le32(b + 36);
    l->cluster_sectors = b[13];
    l->root = le32(b + 44);

    if (le16(b + 510) != 0xaa55 || memcmp(b + 82, "FAT32   ", 8) ||
        le16(b + 11) != SECTOR || b[16] != 2 || le16(b + 17) || le16(b + 19) ||
        le16(b + 22) || le16(b + 40) || le16(b + 42) || !l->cluster_sectors ||
        (l->cluster_sectors & (l->cluster_sectors - 1)) ||
        l->fat_sectors < CHAIN_CHUNK || l->fat_sectors > MAX_CLUSTERS / 64 ||
        !l->fsinfo || l->fsinfo >= reserved)
        return other_fs;
    if (b[65] & 3)
        return unclean;

    l->data = reserved + 2 * l->fat_sectors;
    if (total <= l->data || (limit && total > limit))
        return broken;
    l->clusters = (total - l->data) / l->cluster_sectors;
    if (l->clusters < 65525 || l->clusters > MAX_CLUSTERS - 64 ||
        l->clusters + 2 > l->fat_sectors * FAT_ENTRIES || !in_range(l->root))
        return other_fs;

    if (storage_read_sectors(l->start + total - 1, 1, b) ||
        storage_read_sectors(l->start + l->fsinfo, 1, b))
        return reading;
    if (le32(b) != 0x41615252 || le32(b + 484) != 0x61417272 ||
        le32(b + 508) != 0xaa550000)
        return broken;
    return NULL;
}

/* 32 entries from c on, a multiple of 32, which are all free or each lead to
 * the next cluster: nearly all are. False if check_entry() has to look. */
static bool check_run(uint32_t c, const uint32_t *fat)
{
    uint32_t *used = &g.map[USED][c >> 5], *refs = &g.map[REFS][c >> 5];
    uint32_t any = 0, other = 0;

    if (c == 0 || !in_range(c + 32))
        return false;
    for (int i = 0; i < 32; i++)
    {
        uint32_t v = letoh32(fat[i]) & ENTRY_MASK;
        any |= v;
        other |= v ^ (c + i + 1);
    }

    if (!any)
    {
        g.free += 32;
        return true;
    }
    if (other || (refs[0] & ~1u) || (refs[1] & 1))
        return false;
    *used = ~0u;
    refs[0] |= ~1u;
    refs[1] |= 1;
    return true;
}

static bool check_entry(uint32_t c, uint32_t v)
{
    if (!in_range(c))
        return true;
    if (v == 0)
    {
        g.free++;
        return true;
    }
    set(USED, c, true);
    if (v >= ENTRY_BAD)
        return true;
    if (!in_range(v) || v == c || get(REFS, v))
        return false;
    set(REFS, v, true);
    return true;
}

/* Both FATs. *differs: the one sector which is not the same in both. */
static const char * check_fats(uint32_t *differs)
{
    const struct sdguard_layout *l = &g.l;
    const uint32_t *copy = (uint32_t *)(void *)(chunk + FAT_CHUNK * SECTOR);

    for (uint32_t s = 0; s < l->fat_sectors; s += FAT_CHUNK)
    {
        uint32_t n = MIN(l->fat_sectors - s, FAT_CHUNK);
        uint32_t *fat = whole_fat ? whole_fat + s * FAT_ENTRIES
                                  : (uint32_t *)(void *)chunk;
        if (storage_read_sectors(l->start + l->fat + s, n, fat) ||
            storage_read_sectors(l->start + l->fat + l->fat_sectors + s, n,
                                 (void *)copy))
            return reading;
        sdguard_progress();
        if (too_slow())
            return sdguard_slow;

        for (uint32_t i = 0; i < n * FAT_ENTRIES; i += FAT_ENTRIES)
        {
            uint32_t diff = 0;
            for (int k = 0; k < FAT_ENTRIES; k++)
                diff |= fat[i + k] ^ copy[i + k];
            if (diff)
            {
                /* the power went off between the two, once */
                if (*differs != ~0u)
                    return broken;
                *differs = s + i / FAT_ENTRIES;
            }
        }

        if (s == 0 && (letoh32(fat[1]) & 0x0c000000) != 0x0c000000)
            return unclean;

        for (uint32_t i = 0; i < n * FAT_ENTRIES; i += 32)
        {
            uint32_t c = s * FAT_ENTRIES + i;
            if (check_run(c, fat + i))
                continue;
            for (int k = 0; k < 32; k++)
                if (!check_entry(c + k, letoh32(fat[i + k]) & ENTRY_MASK))
                    return broken;
        }
    }

    for (uint32_t w = 0; w < (l->clusters + 2 + 31) / 32; w++)
        if (g.map[REFS][w] & ~g.map[USED][w])
            return broken;
    return NULL;
}

/* All clusters from c on are ours. False if they can not hold size bytes. */
static bool claim(uint32_t c, uint32_t size, bool dir)
{
    uint32_t need = size / SECTOR / g.l.cluster_sectors +
                    (size % (SECTOR * g.l.cluster_sectors) != 0);
    uint32_t count = 0;

    while (c < ENTRY_BAD)
    {
        if (!in_range(c) || !get(USED, c) || get(OURS, c))
            return false;
        set(OURS, c, true);
        if (dir)
            set(DIRS, c, true);
        count++;
        c = next_of(c);
    }

    return c >= ENTRY_END && count >= need;
}

/* The name of a short entry with its long name before it: is it this one? */
struct name { char text[27]; uint8_t sum; int next; };

static void name_slot(struct name *n, const uint8_t *e)
{
    int order = e[0] & 0x1f;

    if (e[0] & 0x40)
    {
        memset(n->text, 0, sizeof(n->text));
        n->next = order;
        n->sum = e[13];
    }
    if (order != n->next || order < 1 || order > 2 || e[13] != n->sum)
    {
        n->next = -1;
        return;
    }
    n->next--;
    for (int i = 0; i < 13; i++)
    {
        static const uint8_t at[13] = { 1,3,5,7,9,14,16,18,20,22,24,28,30 };
        uint32_t u = le16(e + at[i]);
        n->text[(order - 1) * 13 + i] = u == 0xffff ? 0 : u < 128 ? u : '?';
    }
}

static bool name_is(struct name *n, const uint8_t *e, const char *name)
{
    char text[13];
    uint8_t sum = 0;
    int j = 0;

    for (int i = 0; i < 11; i++)
        sum = (sum << 7) + (sum >> 1) + e[i];
    if (n->next == 0 && n->sum == sum)
        return !strcasecmp(n->text, name);

    for (int i = 0; i < 8 && e[i] != ' '; i++)
        text[j++] = e[i];
    if (e[8] != ' ')
        text[j++] = '.';
    for (int i = 8; i < 11 && e[i] != ' '; i++)
        text[j++] = e[i];
    text[j] = 0;
    return !strcasecmp(text, name);
}

static const char * check_slot(const uint8_t *e, bool ours, int root)
{
    uint32_t c = slot_cluster(e), size = le32(e + 28);
    bool dir = e[11] & ATTR_DIR;

    if (ours && !slot_is_sane(e))
        return broken;
    if (is_dot(e))
        return NULL;
    if (c == 0)
        return dir || size ? broken : NULL;
    if (!in_range(c) || !get(USED, c))
        return broken;

    if (get(REFS, c))
    {
        /* Two entries for the same: the power went off while it got another
         * name. One of them can go, if both are ours; see drop_twin(). */
        if (!ours || !get(OURS, c) || get(DIRS, c) != dir || twice.count++)
            return broken;
        twice.cluster = c;
        twice.size = size;
        return NULL;
    }

    set(REFS, c, true);
    if (dir)
        set(TODO, c, true);
    if (ours || root >= 0)
    {
        if (!claim(c, size, dir))
            return broken;
        if (root >= 0)
            g.roots[root] = c;
    }
    return NULL;
}

/* One folder. twin: only look for entries of twice.cluster and count them. */
static const char * check_folder(uint32_t c, int *twins, uint32_t *sector,
                                 int *slot)
{
    const bool ours = get(OURS, c), top = c == g.l.root;
    struct name name = { .next = -1 };
    uint32_t clusters = 0;
    bool end = false;

    for (; c < ENTRY_BAD; c = next_of(c))
    {
        /* 65536 entries */
        if (!in_range(c) || clusters++ * g.l.cluster_sectors >= 4096)
            return broken;
        if (end && !ours)
            break;
        if (too_slow())     /* a big folder is slow too */
            return sdguard_slow;

        /* Ours are read to the end, others mostly end soon: 4 sectors, then as
         * much again as there was */
        uint32_t n = MIN(g.l.cluster_sectors, ours ? FAT_CHUNK : 4);
        for (uint32_t s = 0; s < g.l.cluster_sectors; s += n, n = s)
        {
            if (end && !ours)
                break;
            if (storage_read_sectors(cluster_sector(c) + s, n, chunk))
                return reading;

            for (const uint8_t *e = chunk; e < chunk + n * SECTOR; e += 32)
            {
                if (end || e[0] == 0)
                {
                    end = true;
                    if (ours && !slot_is_zero(e))
                        return broken;
                    continue;
                }
                if (e[0] == 0xe5)
                    continue;
                if ((e[11] & 0x3f) == ATTR_LFN)
                {
                    if (top)
                        name_slot(&name, e);
                    continue;
                }

                if (twins)
                {
                    if (slot_cluster(e) == twice.cluster && !is_dot(e))
                    {
                        if (le32(e + 28) != twice.size)
                            return broken;
                        ++*twins;
                        *sector = cluster_sector(c) + s + (e - chunk) / SECTOR;
                        *slot = (e - chunk) % SECTOR / 32;
                    }
                }
                else if (!(e[11] & ATTR_VOLID))
                {
                    int root = -1;
                    if (top && (e[11] & ATTR_DIR))
                        root = name_is(&name, e, ".rocknative") ? 0 :
                               name_is(&name, e, "Playlists") ? 1 : -1;
                    if (root >= 0 && g.roots[root])
                        return broken;
                    const char *why = check_slot(e, ours, root);
                    if (why)
                        return why;
                }
                name.next = -1;
            }
        }
    }

    return NULL;
}

static const char * check_folders(void)
{
    if (get(REFS, g.l.root) || !get(USED, g.l.root))
        return broken;
    set(REFS, g.l.root, true);
    set(TODO, g.l.root, true);

    for (bool more = true; more; )
    {
        more = false;
        for (uint32_t w = 0; w < (g.l.clusters + 2 + 31) / 32; w++)
            while (g.map[TODO][w])
            {
                uint32_t c = w * 32 + find_first_set_bit(g.map[TODO][w]);
                set(TODO, c, false);
                more = true;
                sdguard_progress();
                if (too_slow())
                    return sdguard_slow;
                const char *why = check_folder(c, NULL, NULL, NULL);
                if (why)
                    return why;
            }
    }

    return g.roots[0] ? NULL : "there is no folder for it";
}

/* The two repairs, both of what a power cut in our own writes leaves. They
 * go through sdguard_write() like all else. */
static const char * drop_twin(void)
{
    uint32_t sector = 0;
    int twins = 0, slot = 0;

    for (uint32_t c = 2; c < g.l.clusters + 2; c++)
    {
        /* first clusters only: the others follow from them */
        if (!get(DIRS, c))
            continue;
        if (storage_read_sectors(cluster_sector(c), 1, chunk))
            return reading;
        if (!sdguard_is_root(c) &&
            (memcmp(chunk, ".          ", 11) || slot_cluster(chunk) != c))
            continue;
        const char *why = check_folder(c, &twins, &sector, &slot);
        if (why)
            return why;
    }

    if (twins != 2)
        return broken;
    if (storage_read_sectors(sector, 1, chunk))
        return reading;
    chunk[slot * 32] = 0xe5;
    return sdguard_write(sector, 1, chunk) ? not_taken : NULL;
}

static const char * copy_fat_sector(uint32_t s)
{
    const uint32_t at = g.l.start + g.l.fat + s;

    /* Clusters for a file which didn't get as far as its folder belong to
     * nobody. TODO is empty again, it is for those now. */
    for (uint32_t h = 2; h < g.l.clusters + 2; h++)
        if (get(USED, h) && !get(REFS, h))
            for (uint32_t c = h; in_range(c) && !get(TODO, c); c = next_of(c))
                set(TODO, c, true);

    if (storage_read_sectors(at, 1, chunk) ||
        storage_read_sectors(at + g.l.fat_sectors, 1, chunk + SECTOR))
        return reading;

    for (int i = 0; i < FAT_ENTRIES; i++)
    {
        uint32_t c = s * FAT_ENTRIES + i;
        if (le32(chunk + i * 4) == le32(chunk + SECTOR + i * 4))
            continue;
        if (!in_range(c) || (get(USED, c) && !get(OURS, c) && !get(TODO, c)))
            return broken;
    }

    return sdguard_write(at + g.l.fat_sectors, 1, chunk)
            ? not_taken : NULL;
}

/* Does the card give back what it was given? Find out where it can't hurt:
 * in the first cluster which both FATs call free. */
static const char * try_card(uint32_t differs)
{
    const uint32_t count = MIN(g.l.cluster_sectors, 64);
    uint8_t *back = chunk + FAT_CHUNK * SECTOR;
    uint32_t c = 2;

    while (in_range(c) && (get(USED, c) || c / FAT_ENTRIES == differs))
        c += c % 32 || ~g.map[USED][c >> 5] ? 1 : 32;
    if (!in_range(c))
        return "the card is full";

    const uint32_t fat = g.l.start + g.l.fat + c / FAT_ENTRIES;
    if (storage_read_sectors(fat, 1, chunk) ||
        storage_read_sectors(fat + g.l.fat_sectors, 1, back))
        return reading;
    if ((le32(chunk + c % FAT_ENTRIES * 4) & ENTRY_MASK) ||
        (le32(back + c % FAT_ENTRIES * 4) & ENTRY_MASK))
        return broken;

    /* something else each time and in each sector */
    uint32_t x = (uint32_t)current_tick * 2654435761u + c;
    for (uint32_t i = 0; i < count * SECTOR; i += 4)
    {
        x = x * 1664525 + 1013904223;
        memcpy(chunk + i, &x, 4);
    }
    memset(back, 0, count * SECTOR);

    if (sdguard_write(cluster_sector(c), count, chunk))
        return not_taken;
    if (storage_read_sectors(cluster_sector(c), count, back))
        return reading;
    return memcmp(chunk, back, count * SECTOR) ? not_taken : NULL;
}

/* The first way to write which works three times in a row */
static const char * find_way(uint32_t differs)
{
    const char *why = not_taken;

    g.checking = true;
    for (int way = 0; way < SD_WRITE_WAYS && why == not_taken && sdguard_on() &&
                      !too_slow();
         way++)
    {
        sd_ypr0n_set_write_way(way);
        why = NULL;
        for (int i = 0; i < 3 && !why; i++)
            why = try_card(differs);
        ramlog_printf("write test, way %d: %s", way, why ? why : "good");
    }
    g.checking = false;
    if (why)
        sd_ypr0n_set_write_way(0);  /* reading can be fast again */
    return why;
}

#ifdef YPR0N_USB_HW
static bool again;              /* after USB */
#else
enum { again = false };
#endif

const char * sdguard_start(void)
{
    static bool done;
    uint32_t differs = ~0u;

    if (done && !again)
        return "it was checked before";
    done = true;
    check_end = current_tick + CHECK_TICKS;
    if (!again)
        mutex_init(&g.lock);

    if (!sd_write_possible())
        return "the card is write protected";

    /* What stays comes first, so that no hole is left before it */
#ifdef YPR0N_USB_HW
    /* A PC had the card: all from the start */
    static int maps;
    if (maps > 0)
        maps = core_free(maps);
    g.free = 0;
    memset(g.roots, 0, sizeof(g.roots));
    memset(&twice, 0, sizeof(twice));
    int temp = -1, work = -1, fat = -1;
#else
    int maps = -1, temp = -1, work = -1, fat = -1;
#endif
    const char *why = read_layout();

    if (!why)
    {
        size_t words = (g.l.clusters + 2 + 31) / 32;
        maps = core_alloc(words * 4 * KEPT_MAPS);
        temp = core_alloc(words * 4 * (NUM_MAPS - KEPT_MAPS));
        work = core_alloc((2 * FAT_CHUNK + CHAIN_CHUNK) * SECTOR +
                          CACHEALIGN_SIZE);
        if (maps <= 0 || temp <= 0 || work <= 0)
            why = "there is not enough memory";
        else
        {
            core_pin(maps);
            core_pin(temp);
            memset(core_get_data(maps), 0, words * 4 * KEPT_MAPS);
            memset(core_get_data(temp), 0, words * 4 * (NUM_MAPS - KEPT_MAPS));
            for (int i = 0; i < NUM_MAPS; i++)
                g.map[i] = i < KEPT_MAPS
                    ? (uint32_t *)core_get_data(maps) + i * words
                    : (uint32_t *)core_get_data(temp) + (i - KEPT_MAPS) * words;

            core_pin(work);
            chunk = (uint8_t *)CACHEALIGN_UP((uintptr_t)core_get_data(work));
            chain_buf = chunk + 2 * FAT_CHUNK * SECTOR;
            chain_at = ~0u - CHAIN_CHUNK;

            /* nice to have: without it each chain is read from the card */
            fat = core_alloc(g.l.fat_sectors * SECTOR);
            if (fat > 0)
            {
                core_pin(fat);
                whole_fat = core_get_data(fat);
            }
        }
    }

    if (!why)
        why = check_fats(&differs);
    if (!why)
        why = check_folders();
    if (!why && (uint64_t)g.free * g.l.cluster_sectors / 2 < MIN_FREE_KB)
        why = "the card is full";
    if (too_slow()) /* before the first write */
        why = sdguard_slow;
    if (why)
        ramlog_printf("card check: %s", why);

    if (!why)
    {
        g.on = true;
        why = find_way(differs);
        if (!why && differs != ~0u)
            why = copy_fat_sector(differs);
        if (!why && twice.count)
            why = drop_twin();
        if (why)
            g.on = false;
    }

    if (fat > 0)
        core_free(fat);
    if (work > 0)
        core_free(work);
    if (temp > 0)
        core_free(temp);
    whole_fat = NULL;
    chunk = chain_buf = NULL;
    if (why && maps > 0)
#ifdef YPR0N_USB_HW
        maps =
#endif
        core_free(maps);
    return why;
}

#ifdef YPR0N_USB_HW
/** Lending the card to a PC **/

void sdguard_lend(void)
{
    if (!sdguard_pause())
        sdguard_stop("a file was open when the PC took the card");
    g.wrote = false;
    g.lent_to = thread_self();
}

void sdguard_take_back(bool mounted)
{
    uint32_t now;

    if (!g.lent_to)
        return;
    g.lent_to = 0;

    if (sdguard_on() && !mounted)
        sdguard_stop("the PC changed the card");
    else if (sdguard_on() && !g.wrote && fingerprint(&now) && now == g.print)
    {
        if (!fat_guard_started())
            sdguard_stop("the card is not what it seemed");
    }
    else if (sdguard_on())
    {
        /* As at the start. The maps are for the card as it was: nobody may
         * write before the new ones are there. */
        const char *why = "allow-writes is gone";
        g.on = false;
        g.paused = false;
        again = true;
        if (sdguard_allowed())
            why = sdguard_start();
        again = false;
        if (!why && !fat_guard_started())
            why = "the card is not what it seemed";
        if (why)
        {
            g.on = true;        /* it was until now: says so to everybody */
            sdguard_stop(why);
        }
        else
            ramlog_puts("the card is good after the PC");
    }
    g.paused = false;
}
#endif /* YPR0N_USB_HW */

#endif /* HAVE_GUARDED_WRITES */
