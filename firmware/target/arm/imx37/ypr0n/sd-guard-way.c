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
 * sd-guard.c, the first writes: the way to write which works with this card,
 * and the two repairs of what a power cut in our own writes leaves.
 */

#include "config.h"
#include "sd-guard-internal.h"

#ifdef HAVE_GUARDED_WRITES

#ifdef YPR0N_BACKGROUND_CHECK
/* the check's own reads, see sd-guard-check.c */
#define storage_read_sectors(sector, n, buf)    sdg_check_read(sector, n, buf)
#endif

/* The two repairs, both of what a power cut in our own writes leaves. They
 * go through sdguard_write() like all else. */
const char * sdg_drop_twin(void)
{
    uint32_t sector = 0;
    int twins = 0, slot = 0;

    for (uint32_t c = 2; c < sdg.l.clusters + 2; c++)
    {
        /* first clusters only: the others follow from them */
        if (!get(DIRS, c))
            continue;
        if (storage_read_sectors(cluster_sector(c), 1, sdg_chunk))
            return reading;
        if (!sdguard_is_root(c) &&
            (memcmp(sdg_chunk, ".          ", 11) || slot_cluster(sdg_chunk) != c))
            continue;
        const char *why = sdg_check_folder(c, &twins, &sector, &slot);
        if (why)
            return why;
    }

    if (twins != 2)
        return broken;
    if (storage_read_sectors(sector, 1, sdg_chunk))
        return reading;
    sdg_chunk[slot * 32] = 0xe5;
    return sdguard_write(sector, 1, sdg_chunk) ? not_taken : NULL;
}

const char * sdg_copy_fat_sector(uint32_t s)
{
    const uint32_t at = sdg.l.start + sdg.l.fat + s;

    /* Clusters for a file which didn't get as far as its folder belong to
     * nobody. TODO is empty again, it is for those now. */
    for (uint32_t h = 2; h < sdg.l.clusters + 2; h++)
    {
#ifdef YPR0N_BACKGROUND_CHECK
        if (!(h & 0x3fff))
            sdguard_progress();     /* the others have to go on */
#endif
        if (get(USED, h) && !get(REFS, h))
            for (uint32_t c = h; in_range(c) && !get(TODO, c); c = sdg_next_of(c))
                set(TODO, c, true);
    }

    if (storage_read_sectors(at, 1, sdg_chunk) ||
        storage_read_sectors(at + sdg.l.fat_sectors, 1, sdg_chunk + SECTOR))
        return reading;

    for (int i = 0; i < FAT_ENTRIES; i++)
    {
        uint32_t c = s * FAT_ENTRIES + i;
        if (le32(sdg_chunk + i * 4) == le32(sdg_chunk + SECTOR + i * 4))
            continue;
        if (!in_range(c) || (get(USED, c) && !get(OURS, c) && !get(TODO, c)))
            return broken;
    }

    return sdguard_write(at + sdg.l.fat_sectors, 1, sdg_chunk)
            ? not_taken : NULL;
}

/* Does the card give back what it was given? Find out where it can't hurt:
 * in the first cluster which both FATs call free. */
static const char * try_card(uint32_t differs)
{
    const uint32_t count = MIN(sdg.l.cluster_sectors, 64);
    uint8_t *back = sdg_chunk + FAT_CHUNK * SECTOR;
    uint32_t c = 2;

    while (in_range(c) && (get(USED, c) || c / FAT_ENTRIES == differs))
        c += c % 32 || ~sdg.map[USED][c >> 5] ? 1 : 32;
    if (!in_range(c))
        return "the card is full";

    const uint32_t fat = sdg.l.start + sdg.l.fat + c / FAT_ENTRIES;
    if (storage_read_sectors(fat, 1, sdg_chunk) ||
        storage_read_sectors(fat + sdg.l.fat_sectors, 1, back))
        return reading;
    if ((le32(sdg_chunk + c % FAT_ENTRIES * 4) & ENTRY_MASK) ||
        (le32(back + c % FAT_ENTRIES * 4) & ENTRY_MASK))
        return broken;

    /* something else each time and in each sector */
    uint32_t x = (uint32_t)current_tick * 2654435761u + c;
    for (uint32_t i = 0; i < count * SECTOR; i += 4)
    {
        x = x * 1664525 + 1013904223;
        memcpy(sdg_chunk + i, &x, 4);
    }
    memset(back, 0, count * SECTOR);

    if (sdguard_write(cluster_sector(c), count, sdg_chunk))
        return not_taken;
    if (storage_read_sectors(cluster_sector(c), count, back))
        return reading;
    return memcmp(sdg_chunk, back, count * SECTOR) ? not_taken : NULL;
}

/* The first way to write which works three times in a row */
const char * sdg_find_way(uint32_t differs)
{
    const char *why = not_taken;

    sdg.checking = true;
    for (int way = 0; way < SD_WRITE_WAYS && why == not_taken && on_now() &&
                      !sdg_too_slow();
         way++)
    {
        sd_ypr0n_set_write_way(way);
        why = NULL;
        for (int i = 0; i < 3 && !why; i++)
            why = try_card(differs);
        ramlog_printf("write test, way %d: %s", way, why ? why : "good");
    }
    sdg.checking = false;
    if (why)
        sd_ypr0n_set_write_way(0);  /* reading can be fast again */
    return why;
}
#undef storage_read_sectors

#endif /* HAVE_GUARDED_WRITES */
