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
 * sd-guard.c, what may be written: the rules for a sector of a folder, of the
 * FAT, and for file data. See sd-guard.c for how it is used.
 */

#include "config.h"
#include "sd-guard-internal.h"

#ifdef HAVE_GUARDED_WRITES

/** What may be in a folder **/

/* A slot in use, short or long name */
bool sdg_slot_is_sane(const uint8_t *e)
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

    for (uint32_t s = 0; s < sdg.l.cluster_sectors; s++)
    {
        if (storage_read_sectors(cluster_sector(c) + s, 1, sdg_check_buf))
            return false;

        if (first && s == 0 &&
            (memcmp(sdg_check_buf, ".          ", 11) ||
             slot_cluster(sdg_check_buf) != c ||
             memcmp(sdg_check_buf + 32, "..         ", 11)))
            return false;

        for (int i = 0; i < SLOTS; i++)
        {
            const uint8_t *e = sdg_check_buf + i * 32;
            if (end || e[0] == 0)
            {
                end = true;
                if (!slot_is_zero(e))
                    return false;
                continue;
            }
            if (e[0] == 0xe5)
                continue;
            if (!sdg_slot_is_sane(e))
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

        if (!sdg_slot_is_sane(new) || is_dot(new) || is_dot(old))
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

void sdg_fat_written(uint32_t sector, const uint8_t *new, const uint8_t *old)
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
            sdg.free++;
        }
        else if (o == 0)
            sdg.free--;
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

enum kind sdg_classify(uint32_t start, uint32_t count)
{
    const struct sdguard_layout *l = &sdg.l;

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
bool sdg_free_on_card(uint32_t start, uint32_t count)
{
    static uint8_t buf[SECTOR] CACHEALIGN_ATTR;
    const uint32_t first = (start - sdg.l.start - sdg.l.data) / sdg.l.cluster_sectors + 2;
    const uint32_t last = (start - sdg.l.start - sdg.l.data + count - 1) /
                          sdg.l.cluster_sectors + 2;
    uint32_t sector = ~0u;

    for (uint32_t c = first; c <= last; c++)
    {
        if (get(USED, c))
            continue;
        if (sector != c / FAT_ENTRIES)
        {
            sector = c / FAT_ENTRIES;
            if (storage_read_sectors(sdg.l.start + sdg.l.fat + sector, 1, buf))
                return false;
        }
        if (le32(buf + c % FAT_ENTRIES * 4) & ENTRY_MASK)
            return false;
    }
    return true;
}

/* Is this change of one of the file system's own sectors all right? */
bool sdg_change_ok(enum kind kind, uint32_t start)
{
    if (storage_read_sectors(start, 1, sdg_card_buf))
        return false;

    switch (kind)
    {
    case FOLDER:
        return dir_write_ok(sdg_out_buf, sdg_card_buf);
    case FAT_1:
        /* last: everybody reads this one, so the other has to be good */
        return !storage_read_sectors(start + sdg.l.fat_sectors, 1, sdg_check_buf) &&
               !memcmp(sdg_check_buf, sdg_out_buf, SECTOR) &&
               fat_write_ok(start - sdg.l.start - sdg.l.fat, sdg_out_buf, sdg_card_buf);
    case FAT_2:
        /* what the first one holds: the repair at the start. Otherwise both
         * must be the same still. */
        if (storage_read_sectors(start - sdg.l.fat_sectors, 1, sdg_check_buf))
            return false;
        return !memcmp(sdg_check_buf, sdg_out_buf, SECTOR) ||
               (!memcmp(sdg_check_buf, sdg_card_buf, SECTOR) &&
                fat_write_ok(start - sdg.l.start - sdg.l.fat - sdg.l.fat_sectors,
                             sdg_out_buf, sdg_card_buf));
    case INFO:
        return !memcmp(sdg_card_buf, sdg_out_buf, 488) &&
               !memcmp(sdg_card_buf + 496, sdg_out_buf + 496, SECTOR - 496);
    default:
        return false;
    }
}

#endif /* HAVE_GUARDED_WRITES */
