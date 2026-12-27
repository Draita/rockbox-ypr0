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
 * Samsung's "Whimory" on the internal flash, format "W122": finds the page that
 * has a sector. The format and its names are explained in docs/YPR0-FLASH.md.
 * Only in a build with -DYPR0N_FLASH_READ.
 *
 * This only reads. MBoot opens the flash at every start and repairs what a loss
 * of power left behind, so what is found here should be clean. The format has no
 * checksums. Instead everything is checked that must be true of a clean flash,
 * and if anything isn't, ftl_open() gives up with a reason: never a guess, and
 * never a repair.
 */

#include "config.h"

#ifdef YPR0N_FLASH_READ

#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "system.h"
#include "kernel.h"
#include "nfc-imx37.h"
#include "ftl-ypr0n.h"

#define PAGE_SECTORS    NFC_PAGE_SECTORS
#define BLOCKS          NFC_BANK_BLOCKS
#define MAX_SPAN        (NFC_BLOCK_PAGES * NFC_MAX_BANKS)
#define NONE            0xffff

/* Block 0: its last page has the signature, the one before the bad copies */
#define SIGNATURE       0x32323157  /* "W122" */
#define COPIES          4           /* blocks 1 to 4: the bank's own table */
#define SPARE_BLOCKS    5           /* from here: stand-ins for bad blocks */
#define MAX_SPARES      154

#define MAPS            16
#define MAP_BLOCKS      (MAPS + 2)  /* one for the logs, one to change with */
#define MAP_ENTRIES     256
#define LOGS            12
#define FREE            15

#define SEEN            0x00        /* status byte of a table that is in use */
#define SECTOR_MARKS    0x0f0f0f0f  /* these four are in this page of a log */
#define LAST_MARKS      0x000f0f0f  /* also: the last page of one write */

/* The start of a page with a bank's table */
struct bank_table
{
    uint32_t change;                /* the highest of all banks is the newest */
    uint16_t map_vb[65];
    uint16_t pad;
    uint32_t age;                   /* counts down */
    uint32_t place;
    uint16_t bad_at_first, write_fails, erase_fails;
    uint16_t spares_used;
    uint16_t spare_for[800];        /* [n]: the block that spare n stands for */
    uint8_t good[256];              /* a bit per 8 blocks, high bit first */
    uint8_t rest[40];
};

/* The start of a page in a map block */
struct map_page
{
    uint32_t age;                   /* counts down */
    uint32_t idle_vb;
    uint32_t idle_erased;
    uint16_t cached_map;
    uint16_t free_count, free_tail;
    uint16_t wear, map_wear;
    uint16_t free_vb[FREE];
    uint32_t free_erased[FREE];
    uint16_t log_vb[LOGS];
    uint16_t log_lb[LOGS];
    uint32_t log_erased[LOGS];
    uint16_t map_vb[65];
    uint16_t pad;
    uint16_t map_page[65];
    uint8_t rest[42];
    uint16_t map[MAP_ENTRIES];
};

_Static_assert(offsetof(struct bank_table, good) == 0x6d8 &&
               sizeof (struct bank_table) == 2048, "bank table");
_Static_assert(offsetof(struct map_page, map) == 512, "map page");

static union
{
    uint32_t word[NFC_PAGE_SIZE / 4];
    struct bank_table bank;
    struct map_page map;
} page;

static struct
{
    uint16_t spares_used;
    uint16_t spare_for[MAX_SPARES];
    uint8_t good[BLOCKS / 64];
} bank_state[NFC_MAX_BANKS];

/* What is kept of the newest map page */
static uint32_t newest_age;
static uint16_t map_vb[MAP_BLOCKS], map_page_nr[MAP_BLOCKS];

static uint16_t map[MAPS * MAP_ENTRIES];        /* logical to virtual block */
static uint8_t vb_used[BLOCKS / 8];

static struct
{
    uint16_t vb, lb;
    uint16_t page_of[MAX_SPAN];                 /* NONE: not in the log */
} logs[LOGS];

static int banks;
static uint32_t span;           /* pages in a virtual block: all banks */
static uint32_t first_vb;       /* below are the tables and Samsung's images */
static uint32_t user_blocks;

/* For ftl_open(), which must not keep others from working */
static bool opening;
static long open_until, last_pause;
static uint32_t pages_read;

/* Every page comes from here */
static unsigned int get_page(int bank, uint32_t pg, void *data,
                             struct nfc_spare *spare)
{
    if (opening)
    {
        if (TIME_AFTER(current_tick, open_until))
            return NFC_FAILED;
        pages_read++;
        /* others get a fifth of the time, however important this thread is */
        if (TIME_AFTER(current_tick, last_pause + 3))
        {
            sleep(1);
            last_pause = current_tick;
        }
    }
    /* A page takes 0.6 ms or more: the menu and the music come first */
    yield();
    return nfc_read_page(bank, pg, data, spare);
}

/** Virtual to real **/

/* A virtual block is the same block on every bank, and its pages take turns */
static unsigned int read_virtual(uint32_t vb, uint32_t pg, void *data,
                                 struct nfc_spare *spare)
{
    int bank = pg % banks;
    uint32_t block = vb;

    if (vb >= BLOCKS || pg >= span)
        return NFC_FAILED;

    if (!(bank_state[bank].good[vb / 64] >> (7 - vb / 8 % 8) & 1))
        for (int i = 0; i < bank_state[bank].spares_used; i++)
            if (bank_state[bank].spare_for[i] == vb)
            {
                block = SPARE_BLOCKS + i;
                break;
            }

    return get_page(bank, block * NFC_BLOCK_PAGES + pg / banks, data,
                         spare);
}

static const char *check_bank_table(int bank)
{
    const struct bank_table *t = &page.bank;

    if (t->spares_used > MAX_SPARES)
        return "bad blocks: too many";

    for (int i = 0; i < t->spares_used; i++)
    {
        uint32_t vb = t->spare_for[i];
        if (vb == 0 || vb == NONE)
            continue;           /* not used, or the spare itself is bad */
        if (vb >= BLOCKS || (t->good[vb / 64] >> (7 - vb / 8 % 8) & 1))
            return "bad blocks: wrong entry";
        for (int j = 0; j < i; j++)
            if (t->spare_for[j] == vb)
                return "bad blocks: one block twice";
    }

    bank_state[bank].spares_used = t->spares_used;
    memcpy(bank_state[bank].spare_for, t->spare_for,
           sizeof (bank_state[bank].spare_for));
    memcpy(bank_state[bank].good, t->good, sizeof (bank_state[bank].good));
    return NULL;
}

static const char *open_bank(int bank, uint32_t *newest_change)
{
    struct nfc_spare spare;
    uint8_t bad_copy[COPIES];
    uint32_t best_age = 0;
    int best = -1;

    if (get_page(bank, NFC_BLOCK_PAGES - 2, &page, NULL))
        return "list of tables: unreadable";
    memcpy(bad_copy, &page, sizeof (bad_copy));

    for (int i = 0; i < COPIES; i++)
    {
        if (bad_copy[i] == 1)
            continue;
        unsigned int r = get_page(bank, (i + 1) * NFC_BLOCK_PAGES, NULL,
                                       &spare);
        if (r == NFC_BLANK)
            continue;
        if (r)
            return "bank table: unreadable";
        if ((spare.word[1] & 0xff) != SEEN)
            continue;
        if (spare.word[0] == 0 || (best >= 0 && spare.word[0] == best_age))
            return "bank table: wrong age";
        if (best < 0 || spare.word[0] < best_age)
        {
            best_age = spare.word[0];
            best = i;
        }
    }
    if (best < 0)
        return "bank table: none";

    if (get_page(bank, (best + 1) * NFC_BLOCK_PAGES, &page, NULL))
        return "bank table: unreadable";
    if (page.bank.age != best_age)
        return "bank table: ages differ";

    if (bank == 0 || page.bank.change >= *newest_change)
    {
        *newest_change = page.bank.change;
        memcpy(map_vb, page.bank.map_vb, sizeof (map_vb));
    }
    return check_bank_table(bank);
}

/** Logical to virtual **/

/* Each virtual block can have one job only */
static bool claim(uint32_t vb)
{
    if (vb < first_vb || vb >= BLOCKS || (vb_used[vb / 8] >> vb % 8 & 1))
        return false;
    vb_used[vb / 8] |= 1 << vb % 8;
    return true;
}

/* The maps from when the flash was formatted. They have no age or status, and
 * only their map means anything. */
static bool is_first_map(const struct nfc_spare *spare)
{
    return spare->word[0] == 0xffffffff && (spare->word[1] & 0xff) == 0xff;
}

/* The pages of a map block are written in order: find the last one */
static const char *last_in_map_block(uint32_t vb, int *last, uint32_t *age)
{
    struct nfc_spare spare;
    int low = 0, high = span - 1;

    *last = -1;
    while (low <= high)
    {
        int mid = (low + high) / 2;
        unsigned int r = read_virtual(vb, mid, NULL, &spare);

        if (r & NFC_FAILED)
            return "no answer";
        /* An unreadable one can be the end as well: MBoot leaves a page that was
         * cut off, and goes on in another block. It isn't the end of a block
         * that is in use, load_maps() makes sure of that. */
        if (r && (r == NFC_BLANK || mid > 0))
            high = mid - 1;
        else if (r)
            return "map: unreadable page";
        else if (mid == 0 && is_first_map(&spare))
            break;
        else if ((spare.word[1] & 0xff) != SEEN)
            return "map: wrong status";
        else
        {
            *last = mid;
            *age = spare.word[0];
            low = mid + 1;
        }
    }
    return NULL;
}

/* Reads the newest map page into `page` */
static const char *find_newest(void)
{
    const char *why;
    uint32_t vb = 0;
    int nr = -1;

    newest_age = 0xffffffff;
    for (int i = 0; i < MAP_BLOCKS; i++)
    {
        uint32_t age = 0;
        int last;

        if (map_vb[i] < first_vb || map_vb[i] >= BLOCKS)
            return "map: block out of range";
        if ((why = last_in_map_block(map_vb[i], &last, &age)))
            return why;
        if (last < 0)
            continue;
        if (nr >= 0 && age == newest_age)
            return "map: one age twice";
        if (nr < 0 || age < newest_age)
        {
            newest_age = age;
            vb = map_vb[i];
            nr = last;
        }
    }
    if (nr < 0)
        return "map: none";
    if (read_virtual(vb, nr, &page, NULL))
        return "map: unreadable page";
    if (page.map.age != newest_age)
        return "map: ages differ";
    return NULL;
}

/* The blocks that `page` says are in use, and keep what is needed of it */
static const char *check_newest(void)
{
    const struct map_page *m = &page.map;

    for (int i = 0; i < MAP_BLOCKS - 1; i++)
    {
        bool known = false;
        for (int j = 0; j < MAP_BLOCKS; j++)
            known |= map_vb[j] == m->map_vb[i];
        if (!known || !claim(m->map_vb[i]) || m->map_page[i] >= span)
            return "map: wrong block";
    }
    if (!claim(m->idle_vb))
        return "map: wrong idle block";

    if (m->free_count > FREE || m->free_tail >= FREE)
        return "free blocks: wrong number";
    for (int i = 0; i < m->free_count; i++)
        if (!claim(m->free_vb[(m->free_tail + i) % FREE]))
            return "free blocks: wrong block";

    for (int i = 0; i < LOGS; i++)
    {
        logs[i].vb = m->log_vb[i];
        logs[i].lb = m->log_lb[i];
        if (logs[i].vb == NONE)
            continue;
        if (logs[i].lb >= user_blocks || !claim(logs[i].vb))
            return "log: wrong block";
        for (int j = 0; j < i; j++)
            if (logs[j].vb != NONE && logs[j].lb == logs[i].lb)
                return "log: one block twice";
    }

    memcpy(map_vb, m->map_vb, sizeof (map_vb));
    memcpy(map_page_nr, m->map_page, sizeof (map_page_nr));
    return NULL;
}

static const char *load_maps(void)
{
    struct nfc_spare spare;

    for (int i = 0; i < MAPS + 1; i++)
    {
        /* A page after the last one in use: something was cut off here */
        if (map_page_nr[i] + 1u < span &&
            read_virtual(map_vb[i], map_page_nr[i] + 1, NULL, &spare)
                != NFC_BLANK)
            return "map: not closed properly";
        if (i == MAPS)
            break;              /* that one has no map, only the logs */

        if (read_virtual(map_vb[i], map_page_nr[i], &page, &spare))
            return "map: unreadable page";
        if (!(map_page_nr[i] == 0 && is_first_map(&spare)) &&
            ((spare.word[1] & 0xff) != SEEN || spare.word[0] < newest_age ||
             page.map.age != spare.word[0]))
            return "map: wrong page";

        /* Logical blocks go round the maps */
        for (uint32_t lb = i; lb < user_blocks; lb += MAPS)
        {
            uint32_t vb = page.map.map[lb / MAPS];
            if (!claim(vb))
                return "map: wrong entry";
            map[lb] = vb;
        }
    }

    /* By now every block must have had its turn: none can be missing */
    for (uint32_t vb = first_vb; vb < BLOCKS; vb++)
        if (!(vb_used[vb / 8] >> vb % 8 & 1))
            return "map: a block is missing";
    return NULL;
}

/* A log has the newest pages of one logical block, always whole ones, in the
 * order in which they were written. Each is on the same bank as it would be in
 * its own place, for which pages are left out. */
static const char *load_log(int nr)
{
    struct nfc_spare spare;
    bool complete = true;

    memset(logs[nr].page_of, 0xff, sizeof (logs[nr].page_of));

    for (uint32_t pg = 0; pg < span; pg++)
    {
        unsigned int r = read_virtual(logs[nr].vb, pg, NULL, &spare);
        if (r == NFC_BLANK)
            continue;
        /* Sectors 1 to 3 tell whose page it is. If another one is damaged only
         * its data is lost, which ftl_read() will report. */
        if (r & ~0xf1u)
            return "log: unreadable page";

        uint32_t lpage = spare.word[0];
        if (lpage >= span || lpage % banks != pg % banks)
            return "log: wrong page number";
        if (spare.word[1] != SECTOR_MARKS ||
            (spare.word[2] != SECTOR_MARKS && spare.word[2] != LAST_MARKS))
            return "log: wrong marks";

        complete = spare.word[2] == LAST_MARKS;
        logs[nr].page_of[lpage] = pg;
    }
    /* MBoot ignores such a last write, and tidies up */
    return complete ? NULL : "log: not closed properly";
}

static const char *open_all(void)
{
    const char *why;
    uint32_t change = 0;

    user_blocks = 0;            /* nothing can be read until all is well */
    memset(vb_used, 0, sizeof (vb_used));

    if ((why = nfc_open(&banks)))
        return why;

    /* The same sums as Samsung's: 1/21 of all blocks in reserve, 296 blocks
     * for its own images, the rest for the partitions */
    uint32_t images = (296 + banks) / banks;
    uint32_t users = BLOCKS / 256 * 244 - images;
    span = NFC_BLOCK_PAGES * banks;
    first_vb = BLOCKS - MAP_BLOCKS - users - 20 + 4 + 1;

    if (get_page(0, NFC_BLOCK_PAGES - 1, &page, NULL))
        return "signature: unreadable";
    if (page.word[0] != SIGNATURE)
        return "signature: not W122";

    for (int bank = 0; bank < banks; bank++)
        if ((why = open_bank(bank, &change)))
            return why;

    /* For the range checks: claim() is only used from here on */
    user_blocks = users;
    if ((why = find_newest()) || (why = check_newest()) || (why = load_maps()))
        goto refuse;

    for (int i = 0; i < LOGS; i++)
        if (logs[i].vb != NONE && (why = load_log(i)))
            goto refuse;
    return NULL;

refuse:
    user_blocks = 0;
    return why;
}

const char *ftl_open(long ticks)
{
    pages_read = 0;
    last_pause = current_tick;
    open_until = current_tick + ticks;
    opening = true;
    const char *why = open_all();
    opening = false;
    return why && TIME_AFTER(current_tick, open_until) ? "too slow" : why;
}

void ftl_open_within(long ticks)
{
    if (opening && TIME_AFTER(open_until, current_tick + ticks))
        open_until = current_tick + ticks;
}

uint32_t ftl_open_pages(void)
{
    return pages_read;
}

int ftl_logs(void)
{
    int n = 0;
    for (int i = 0; i < LOGS; i++)
        n += logs[i].vb != NONE;
    return n;
}

uint32_t ftl_sectors(void)
{
    return user_blocks * span * PAGE_SECTORS;
}

/** Reading **/

/* `count` sectors from one page */
static bool read_part(uint32_t vb, uint32_t pg, uint32_t lpage, uint32_t first,
                      uint32_t count, void *buf, bool log)
{
    struct nfc_spare spare;
    bool whole = count == PAGE_SECTORS;
    unsigned int wanted = ((1u << count) - 1) << first;
    unsigned int r = read_virtual(vb, pg, whole ? buf : &page, &spare);

    if ((r & NFC_FAILED) || (r & wanted))
        return false;
    /* A block can have pages that nobody wrote yet: Samsung's code gives them
     * as they are too, all ff. In a log this one was seen with data. */
    if (r == NFC_BLANK && log)
        return false;
    /* The page says itself which one it is */
    if (r != NFC_BLANK && !(r & 2) && spare.word[0] != lpage)
        return false;
    if (!whole)
        memcpy(buf, (const char *)&page + first * 512, count * 512);
    return true;
}

int ftl_read(uint32_t sector, uint32_t count, void *buf)
{
    uint8_t *out = buf;
    int result = 0;

    if (sector > ftl_sectors() || count > ftl_sectors() - sector)
        return -1;

    while (count > 0)
    {
        uint32_t lb = sector / PAGE_SECTORS / span;
        uint32_t lpage = sector / PAGE_SECTORS % span;
        uint32_t first = sector % PAGE_SECTORS;
        uint32_t n = MIN(count, PAGE_SECTORS - first);
        uint32_t vb = map[lb], pg = lpage;
        bool log = false;

        for (int i = 0; i < LOGS; i++)
            if (logs[i].vb != NONE && logs[i].lb == lb &&
                logs[i].page_of[lpage] != NONE)
            {
                vb = logs[i].vb;
                pg = logs[i].page_of[lpage];
                log = true;
            }

        if (!read_part(vb, pg, lpage, first, n, out, log))
        {
            memset(out, 0, n * 512);
            result = -1;
        }
        sector += n;
        count -= n;
        out += n * 512;
    }
    return result;
}

#endif /* YPR0N_FLASH_READ */
