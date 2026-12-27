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
 * sd-guard.c, the check at the start: the layout of the card, both FATs and
 * all folders, and the start itself (also in the background).
 */

#include "config.h"
#include "sd-guard-internal.h"

#ifdef HAVE_GUARDED_WRITES

const char sdguard_slow[] = "the card answers slowly";
long sdg_slow_end;

#ifdef YPR0N_BACKGROUND_CHECK
#define CHECK_ABORT()   do { \
        if (!sdg.dead && TIME_AFTER(current_tick, sdg.check_end)) \
            sdg_abandon("the check took too long"); \
        if (sdg.dead) return aborted; \
    } while (0)

static const char aborted[] = "the check was stopped";
#else
#define CHECK_ABORT()   do { } while (0)
#endif

#ifdef YPR0N_BACKGROUND_CHECK
volatile unsigned long sdguard_reads;   /* all reads, see sdmmc_host.c */
static unsigned long own_reads;         /* the check's */

/* The card is one, and each read of the others waits for ours. While init()
 * loads the theme and the music database, the check reads only when nobody
 * else has for 20 ms; the rest of the time is the others', and the CPU work
 * of the start is the check's time. */
int sdg_check_read(uint32_t sector, uint32_t n, void *buf)
{
    if (sdg.polite && is_checker())
    {
        static unsigned long seen;      /* theirs, when we looked last */
        unsigned long now;

        while (sdg.polite && !sdg.dead &&
               (now = sdguard_reads - own_reads) != seen)
        {
            seen = now;
            sleep(HZ / 50);
        }
    }
    own_reads++;
    return card_read(sector, n, buf);
}
#undef card_read
#define card_read(sector, n, buf)    sdg_check_read(sector, n, buf)
#endif

static uint32_t chain_at;       /* first FAT sector in chain_buf */
static uint8_t *chain_buf;
static uint32_t *whole_fat;     /* the first FAT as check_fats() read it, or
                                   NULL if there is no memory for it */

struct sdg_twin sdg_twice;
uint8_t *sdg_chunk;

/* What the FAT says about a cluster, 0 if it can not be read */
uint32_t sdg_next_of(uint32_t c)
{
    if (whole_fat)
        return letoh32(whole_fat[c]) & ENTRY_MASK;

    uint32_t sector = c / FAT_ENTRIES;
    if (sdg_too_slow())
        return 0;
    if (sector < chain_at || sector >= chain_at + CHAIN_CHUNK)
    {
        chain_at = MIN(sector, sdg.l.fat_sectors - CHAIN_CHUNK);
        if (card_read(sdg.l.start + sdg.l.fat + chain_at, CHAIN_CHUNK,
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
    struct sdguard_layout *l = &sdg.l;
    uint8_t *b = sdg_card_buf;

    if (card_read(0, 1, b))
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
        if (card_read(l->start, 1, b))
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

    if (card_read(l->start + total - 1, 1, b) ||
        card_read(l->start + l->fsinfo, 1, b))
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
    uint32_t *used = &sdg.map[USED][c >> 5], *refs = &sdg.map[REFS][c >> 5];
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
        sdg.free += 32;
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
        sdg.free++;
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

#ifdef YPR0N_BACKGROUND_CHECK
/* Not 128 kB at once: the music and the menu read the card as well, and wait
 * for each read of ours. After each part the others get their turn. */
#define READ_STEP   32
static int read_long(uint32_t sector, uint32_t n, void *buf)
{
    while (n)
    {
        uint32_t k = MIN(n, READ_STEP);

        if (card_read(sector, k, buf))
            return -1;
        sector += k;
        n -= k;
        buf = (uint8_t *)buf + k * SECTOR;
        sdguard_progress();
        if (sdg.dead)
            return -1;
    }
    return 0;
}
#else
#define read_long(sector, n, buf)   card_read(sector, n, buf)
#endif

/* Both FATs. *differs: the one sector which is not the same in both. */
static const char * check_fats(uint32_t *differs)
{
    const struct sdguard_layout *l = &sdg.l;
    const uint32_t *copy = (uint32_t *)(void *)(sdg_chunk + FAT_CHUNK * SECTOR);

    for (uint32_t s = 0; s < l->fat_sectors; s += FAT_CHUNK)
    {
        uint32_t n = MIN(l->fat_sectors - s, FAT_CHUNK);
        uint32_t *fat = whole_fat ? whole_fat + s * FAT_ENTRIES
                                  : (uint32_t *)(void *)sdg_chunk;
        if (read_long(l->start + l->fat + s, n, fat) ||
            read_long(l->start + l->fat + l->fat_sectors + s, n,
                      (void *)copy))
            return reading;
        sdguard_progress();
        CHECK_ABORT();
        if (sdg_too_slow())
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
        if (sdg.map[REFS][w] & ~sdg.map[USED][w])
            return broken;
    return NULL;
}

/* All clusters from c on are ours. False if they can not hold size bytes. */
static bool claim(uint32_t c, uint32_t size, bool dir)
{
    uint32_t need = size / SECTOR / sdg.l.cluster_sectors +
                    (size % (SECTOR * sdg.l.cluster_sectors) != 0);
    uint32_t count = 0;

    while (c < ENTRY_BAD)
    {
        if (!in_range(c) || !get(USED, c) || get(OURS, c))
            return false;
        set(OURS, c, true);
        if (dir)
            set(DIRS, c, true);
        count++;
        c = sdg_next_of(c);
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

#ifdef YPR0N_DEBUG
/* The buttons can come from a PC in this build. So of /.rocknative only two
 * folders are ours, and nothing else on the card. */
#define ROOTS_IN    "/.rocknative"
static const char * const root_names[2] = { "debug-rockbox", "debug" };
static uint32_t roots_in;       /* first cluster of that folder */
#else
static const char * const root_names[2] = { ".rocknative", "Playlists" };
#endif

static const char * check_slot(const uint8_t *e, bool ours, int root)
{
    uint32_t c = slot_cluster(e), size = le32(e + 28);
    bool dir = e[11] & ATTR_DIR;

    if (ours && !sdg_slot_is_sane(e))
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
        if (!ours || !get(OURS, c) || get(DIRS, c) != dir || sdg_twice.count++)
            return broken;
        sdg_twice.cluster = c;
        sdg_twice.size = size;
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
            sdg.roots[root] = c;
    }
    return NULL;
}

/* One folder. twin: only look for entries of twice.cluster and count them. */
const char * sdg_check_folder(uint32_t c, int *twins, uint32_t *sector,
                                 int *slot)
{
    const bool ours = get(OURS, c);
#ifdef YPR0N_DEBUG
    const bool card_root = c == sdg.l.root;
    const bool top = card_root || (roots_in && c == roots_in);
#else
    const bool top = c == sdg.l.root;
#endif
    struct name name = { .next = -1 };
    uint32_t clusters = 0;
    bool end = false;

    for (; c < ENTRY_BAD; c = sdg_next_of(c))
    {
        /* 65536 entries */
        if (!in_range(c) || clusters++ * sdg.l.cluster_sectors >= 4096)
            return broken;
        if (end && !ours)
            break;
        if (sdg_too_slow())     /* a big folder is slow too */
            return sdguard_slow;

        /* Ours are read to the end, others mostly end soon: 4 sectors, then as
         * much again as there was */
        uint32_t n = MIN(sdg.l.cluster_sectors, ours ? FAT_CHUNK : 4);
        for (uint32_t s = 0; s < sdg.l.cluster_sectors; s += n, n = s)
        {
            if (end && !ours)
                break;
            if (card_read(cluster_sector(c) + s, n, sdg_chunk))
                return reading;

            for (const uint8_t *e = sdg_chunk; e < sdg_chunk + n * SECTOR; e += 32)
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
                    if (slot_cluster(e) == sdg_twice.cluster && !is_dot(e))
                    {
                        if (le32(e + 28) != sdg_twice.size)
                            return broken;
                        ++*twins;
                        *sector = cluster_sector(c) + s + (e - sdg_chunk) / SECTOR;
                        *slot = (e - sdg_chunk) % SECTOR / 32;
                    }
                }
                else if (!(e[11] & ATTR_VOLID))
                {
                    int root = -1;
#ifdef YPR0N_DEBUG
                    if (card_root)
                    {
                        if ((e[11] & ATTR_DIR) &&
                            name_is(&name, e, &ROOTS_IN[1]))
                        {
                            if (roots_in)
                                return broken;
                            roots_in = slot_cluster(e);
                        }
                    }
                    else
#endif
                    if (top && (e[11] & ATTR_DIR))
                        root = name_is(&name, e, root_names[0]) ? 0 :
                               name_is(&name, e, root_names[1]) ? 1 : -1;
                    if (root >= 0 && sdg.roots[root])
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
#ifdef YPR0N_DEBUG
    roots_in = 0;
#endif
    if (get(REFS, sdg.l.root) || !get(USED, sdg.l.root))
        return broken;
    set(REFS, sdg.l.root, true);
    set(TODO, sdg.l.root, true);

    for (bool more = true; more; )
    {
        more = false;
        for (uint32_t w = 0; w < (sdg.l.clusters + 2 + 31) / 32; w++)
            while (sdg.map[TODO][w])
            {
                uint32_t c = w * 32 + find_first_set_bit(sdg.map[TODO][w]);
                set(TODO, c, false);
                more = true;
                sdguard_progress();
                CHECK_ABORT();
                if (sdg_too_slow())
                    return sdguard_slow;
                const char *why = sdg_check_folder(c, NULL, NULL, NULL);
                if (why)
                    return why;
            }
    }

    return sdg.roots[0] ? NULL : "there is no folder for it";
}

#ifndef YPR0N_BACKGROUND_CHECK

const char * sdguard_start(void)
{
    static bool done;
    uint32_t differs = ~0u;

    if (done && !sdg_again)
        return "it was checked before";
    done = true;
    sdg_slow_end = current_tick + CHECK_TICKS;
    if (!sdg_again)
        mutex_init(&sdg.lock);

    if (!sd_write_possible())
        return "the card is write protected";

    /* What stays comes first, so that no hole is left before it */
#ifdef YPR0N_USB_HW
    /* A PC had the card: all from the start */
    static int maps;
    if (maps > 0)
        maps = core_free(maps);
    sdg.free = 0;
    memset(sdg.roots, 0, sizeof(sdg.roots));
    memset(&sdg_twice, 0, sizeof(sdg_twice));
    int temp = -1, work = -1, fat = -1;
#else
    int maps = -1, temp = -1, work = -1, fat = -1;
#endif
    const char *why = read_layout();

    if (!why)
    {
        size_t words = (sdg.l.clusters + 2 + 31) / 32;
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
                sdg.map[i] = i < KEPT_MAPS
                    ? (uint32_t *)core_get_data(maps) + i * words
                    : (uint32_t *)core_get_data(temp) + (i - KEPT_MAPS) * words;

            core_pin(work);
            sdg_chunk = (uint8_t *)CACHEALIGN_UP((uintptr_t)core_get_data(work));
            chain_buf = sdg_chunk + 2 * FAT_CHUNK * SECTOR;
            chain_at = ~0u - CHAIN_CHUNK;

            /* nice to have: without it each chain is read from the card */
            fat = core_alloc(sdg.l.fat_sectors * SECTOR);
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
    if (!why && (uint64_t)sdg.free * sdg.l.cluster_sectors / 2 < MIN_FREE_KB)
        why = "the card is full";
    if (sdg_too_slow()) /* before the first write */
        why = sdguard_slow;
    if (why)
        ramlog_printf("card check: %s", why);

    if (!why)
    {
        sdg.on = true;
        why = sdg_find_way(differs);
        if (!why && differs != ~0u)
            why = sdg_copy_fat_sector(differs);
        if (!why && sdg_twice.count)
            why = sdg_drop_twin();
        if (why)
            sdg.on = false;
    }

    if (fat > 0)
        core_free(fat);
    if (work > 0)
        core_free(work);
    if (temp > 0)
        core_free(temp);
    whole_fat = NULL;
    sdg_chunk = chain_buf = NULL;
    if (why && maps > 0)
#ifdef YPR0N_USB_HW
        maps =
#endif
        core_free(maps);
    return why;
}
#else /* YPR0N_BACKGROUND_CHECK */

/* The memory of the check: from sdguard_reserve() until it is given back */
static int mem_maps = -1, mem_temp = -1, mem_work = -1, mem_fat = -1;

/* all: the maps as well, which stay for as long as writing is on */
void sdg_free_mem(bool all)
{
    if (mem_fat > 0)
        core_free(mem_fat);
    if (mem_work > 0)
        core_free(mem_work);
    if (mem_temp > 0)
        core_free(mem_temp);
    mem_fat = mem_work = mem_temp = -1;
    whole_fat = NULL;
    sdg_chunk = chain_buf = NULL;
    if (all && mem_maps > 0)
        mem_maps = core_free(mem_maps);
}

/* The memory and the layout, reading only the boot sector of the card. In
 * init, before the audio buffer takes the rest. NULL, or why not. */
static const char * reserve(void)
{
    static bool done;

    if (done && !sdg_again)
        return "it was checked before";
    done = true;
    sdg_slow_end = current_tick + CHECK_TICKS;
    sdg.check_end = sdg_slow_end;   /* also after a PC wrote: the re-check has its own time */
    if (!sdg_again)
        mutex_init(&sdg.lock);

    if (!sd_write_possible())
        return "the card is write protected";

    /* What stays comes first, so that no hole is left before it */
#ifdef YPR0N_USB_HW
    /* A PC had the card: all from the start. The memory of the check at the
     * start may not have been given back yet (the main thread does that, when
     * it gets to it): it is now, with its handles, here and not twice. Else
     * those handles would be lost, and the main thread's reclaim() would free
     * the memory of this check while it runs. */
    if (sdg_again)
    {
        sdg_free_mem(true);
        sdg.freed = true;
    }
    sdg.free = 0;
    memset(sdg.roots, 0, sizeof(sdg.roots));
    memset(&sdg_twice, 0, sizeof(sdg_twice));
#endif
    mem_maps = mem_temp = mem_work = mem_fat = -1;
    const char *why = read_layout();

    if (!why)
    {
        size_t words = (sdg.l.clusters + 2 + 31) / 32;
        mem_maps = core_alloc(words * 4 * KEPT_MAPS);
        mem_temp = core_alloc(words * 4 * (NUM_MAPS - KEPT_MAPS));
        mem_work = core_alloc((2 * FAT_CHUNK + CHAIN_CHUNK) * SECTOR +
                              CACHEALIGN_SIZE);
        if (mem_maps <= 0 || mem_temp <= 0 || mem_work <= 0)
            why = "there is not enough memory";
        else
        {
            core_pin(mem_maps);
            core_pin(mem_temp);
            memset(core_get_data(mem_maps), 0, words * 4 * KEPT_MAPS);
            memset(core_get_data(mem_temp), 0,
                   words * 4 * (NUM_MAPS - KEPT_MAPS));
            for (int i = 0; i < NUM_MAPS; i++)
                sdg.map[i] = i < KEPT_MAPS
                    ? (uint32_t *)core_get_data(mem_maps) + i * words
                    : (uint32_t *)core_get_data(mem_temp) +
                      (i - KEPT_MAPS) * words;

            core_pin(mem_work);
            sdg_chunk = (uint8_t *)CACHEALIGN_UP(
                                (uintptr_t)core_get_data(mem_work));
            chain_buf = sdg_chunk + 2 * FAT_CHUNK * SECTOR;
            chain_at = ~0u - CHAIN_CHUNK;

            /* nice to have: without it each chain is read from the card */
            mem_fat = core_alloc(sdg.l.fat_sectors * SECTOR);
            if (mem_fat > 0)
            {
                core_pin(mem_fat);
                whole_fat = core_get_data(mem_fat);
            }
        }
    }

    if (why)
        sdg_free_mem(true);
    return why;
}

/* The check itself, after reserve(): NULL if the card is good. Writing is on
 * (g.on) from the first test write on, for the check alone, see writing_ok(). */
static const char * run_check(void)
{
    uint32_t differs = ~0u;
    const char *why = check_fats(&differs);

    if (!why)
        why = check_folders();
    if (!why && (uint64_t)sdg.free * sdg.l.cluster_sectors / 2 < MIN_FREE_KB)
        why = "the card is full";
    if (sdg_too_slow()) /* before the first write */
        why = sdguard_slow;
    CHECK_ABORT();

    if (!why)
    {
        sdg.on = true;
        why = sdg_find_way(differs);
        if (!why && differs != ~0u)
            why = sdg_copy_fat_sector(differs);
        if (!why && sdg_twice.count)
            why = sdg_drop_twin();
        if (why)
            sdg.on = false;
    }
    return why;
}

/* Synchronous: after USB, where the file system is quiet */
const char * sdguard_start(void)
{
    const char *why = reserve();

    if (!why)
    {
        why = run_check();
        sdg_free_mem(why != NULL);
    }
    return why;
}

/* The check in the background. In init: the memory, as above, and the layout.
 * Then CHECKING until sdguard_launch()'s thread says yes or no. NULL, or why
 * not; then there is no check and the main thread has been told. */
const char * sdguard_begin(void)
{
    const char *why = reserve();

    sdg.main = thread_self();
    if (why)
    {
        sdg.reason = why;
        ramlog_printf("check: %s", why);
        sdguard_stopped();
        return why;
    }
    sdg.check_end = current_tick + CHECK_TICKS;
    sdg.polite = true;
    sdg.pending = true;
    return NULL;
}

void sdguard_init_done(void)
{
    sdg.polite = false;
}

/* Places for the emulator's list of functions to see: the time of the end */
static void __attribute__((noinline)) check_yes(void) { asm volatile (""); }
static void __attribute__((noinline)) check_no(void) { asm volatile (""); }

/* The end, whoever runs it. The yes is one write: pending false with g.on true. */
static void check_body(bool threaded)
{
    sdg.threaded = threaded;
    sdg.checker = thread_self();

    const char *why = run_check();
    if (!why && !sdg.dead)
    {
        /* the file system of Rockbox: the same one? (not a file system lock:
         * a main thread which holds it may be waiting for us) */
        if (!fat_guard_started())
            why = "the card is not what it seemed";
    }

    if (sdg.dead || why)
        check_no();
    if (sdg.dead)
        sdg.on = false;               /* stopped, or too late */
    else if (TIME_AFTER(current_tick, sdg.check_end))
    {
        sdg.on = false;
        sdg_abandon("the check took too long");
    }
    else if (why)
    {
        sdg.on = false;
        if (!sdg.reason)
            sdg.reason = why;
        sdg.pending = false;
        ramlog_printf("check: %s", why);
        sdguard_stopped();
    }
    else
    {
        sdg.pending = false;          /* the yes */
        check_yes();
        ramlog_puts("check: writing is on");
    }
    sdg.pending = false;
    sdg.finished = true;
    button_queue_post(SYS_WRITES_CHECKED, 0);
    sdg.checker = 0;
}

static uint32_t check_stack[0x1400 / sizeof (uint32_t)];

static void check_thread(void)
{
    check_body(true);
}

/* After sdguard_begin() succeeded. Without a thread the main thread checks. */
void sdguard_launch(void)
{
    unsigned int id = create_thread(check_thread, check_stack,
                                    sizeof (check_stack), 0, "card check"
                                    IF_PRIO(, PRIORITY_BACKGROUND)
                                    IF_COP(, CPU));
    if (!id)
        check_body(false);
}

/* The check is over, whatever it said: the main thread may do what waited */
bool sdguard_check_over(void)
{
    return sdg.finished;
}

/* For sdguard_progress(): this thread must not feed the watchdog, a main
 * thread which hangs has to be seen */
bool sdguard_background(void)
{
    return sdg.threaded && is_checker();
}
#undef card_read
#endif /* YPR0N_BACKGROUND_CHECK */

#endif /* HAVE_GUARDED_WRITES */
