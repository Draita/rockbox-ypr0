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
 * Register use follows Freescale's mx_sdhci.c (2.6.24 BSP),
 * Copyright (C) 2005-2007 Pierre Ossman
 * Copyright 2008 Freescale Semiconductor, Inc.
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
 * Stage 3 of the test program: reads the card and checks what it reads.
 */

#include "config.h"
#include "esdhc-imx37-internal.h"

#ifdef BOOTLOADER

/** Test program, stage 3 **/

#include "console-ypr0n.h"
#include "crc32.h"
#include "file_internal.h"
#include "ypr0n-stages.h"

/* Two pieces of 4 MB: the start of the file system, and of the files */
#define TEST_PIECES     2
#define TEST_SECTORS    (4 * 2048)
#define TEST_CHUNK      128     /* sectors */

/* one word more, to read to odd addresses */
static uint8_t test_buf[TEST_CHUNK * SD_BLOCK_SIZE + 4] CACHEALIGN_ATTR;

/* The file system of the first partition, or of a card without any */
struct test_fs
{
    uint32_t start;         /* boot sector */
    uint32_t data;          /* first sector of cluster 2 */
    uint32_t root;          /* first sector of the root folder */
    unsigned int cluster_sectors;
};

/* crc: of the sectors before, 0 for the first. The CRC-32 of zip and
 * cksum -o3, which crc-linux prints for the same sectors. */
static int test_read(uint32_t sector, int count, int misalign, uint32_t *crc)
{
    uint32_t value = ~*crc;

    while (count > 0)
    {
        int n = MIN(count, TEST_CHUNK);
        wdt_feed();
        int rc = storage_read_sectors(sector, n, test_buf + misalign);
        if (rc)
        {
            con_printf("read error %d at %lu\n", rc, (unsigned long)sector);
            return rc;
        }
        value = crc_32r(test_buf + misalign, n * SD_BLOCK_SIZE, value);
        sector += n;
        count -= n;
    }

    *crc = ~value;
    return 0;
}

static unsigned int le16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | ((uint32_t)le16(p + 2) << 16);
}

/* Also leaves the boot sector in test_buf */
static bool test_find_fs(struct test_fs *fs)
{
    uint32_t crc = 0;

    if (test_read(0, 1, 0, &crc))
        return false;
    con_printf("sector 0  crc %08lx\n", (unsigned long)crc);
    if (le16(test_buf + 510) != 0xaa55)
        return false;

    fs->start = 0;
    if (le16(test_buf + 11) != SD_BLOCK_SIZE)
    {
        fs->start = le32(test_buf + 0x1be + 8);
        crc = 0;
        if (test_read(fs->start, 1, 0, &crc))
            return false;
        con_printf("boot %lu  crc %08lx\n", (unsigned long)fs->start,
                   (unsigned long)crc);
    }

    /* only FAT32 has no 16 bit FAT size */
    fs->cluster_sectors = test_buf[13];
    if (le16(test_buf + 510) != 0xaa55 || le16(test_buf + 22) != 0 ||
        le16(test_buf + 11) != SD_BLOCK_SIZE || fs->cluster_sectors == 0)
        return false;

    fs->data = fs->start + le16(test_buf + 14) +
               test_buf[16] * le32(test_buf + 36);
    fs->root = fs->data + (le32(test_buf + 44) - 2) * fs->cluster_sectors;
    return true;
}

/* The short names in the first cluster, enough to recognise the card */
static void test_list_root(const struct test_fs *fs)
{
    uint32_t crc = 0;
    int n = MIN(fs->cluster_sectors, TEST_CHUNK);
    int shown = 0;

    if (test_read(fs->root, n, 0, &crc))
        return;

    for (const uint8_t *e = test_buf;
         e < test_buf + n * SD_BLOCK_SIZE && e[0] && shown < 12; e += 32)
    {
        /* deleted, or a volume label or part of a long name */
        if (e[0] == 0xe5 || (e[11] & 0x08))
            continue;
        con_printf("%.8s.%.3s%s", e, e + 8, (e[11] & 0x10) ? "/ " : "  ");
        if (++shown % 2 == 0)
            con_printf("\n");
    }
    con_printf("\n");
}

/* Read the pieces and print their checksums and the speed */
static int test_pass(const uint32_t *pieces, int misalign, uint32_t *crcs)
{
    unsigned int errors = esdhc.errors;
    long start = current_tick;

    for (int i = 0; i < TEST_PIECES; i++)
    {
        crcs[i] = 0;
        if (test_read(pieces[i], TEST_SECTORS, misalign, &crcs[i]))
            return -1;
    }

    long ticks = MAX(current_tick - start, 1);
    con_printf("%lu kHz: %ld kB/s, %u errors\n",
               (unsigned long)esdhc.bus_clock / 1000,
               TEST_PIECES * TEST_SECTORS / 2 * HZ / ticks,
               esdhc.errors - errors);
    for (int i = 0; i < TEST_PIECES; i++)
        con_printf(" %lu+%d crc %08lx\n", (unsigned long)pieces[i],
                   TEST_SECTORS, (unsigned long)crcs[i]);

    /* the layer above tries again, so an error need not show in the data */
    return esdhc.errors == errors ? 0 : -1;
}

bool stage_sd_crc(uint32_t *crc)
{
    static bool started;

    if (!started)
    {
        filesystem_init();
        storage_init();
        started = true;
    }
    unsigned int errors = esdhc.errors;
    *crc = 0;
    return esdhc.usable && sd_ypr0n_inserted() &&
           test_read(0, TEST_SECTORS, 0, crc) == 0 && esdhc.errors == errors;
}

int stage_sd(void)
{
    con_printf("SD card, read only\n");

    filesystem_init();      /* the disk cache, sdmmc_host borrows from it */
    storage_init();

    con_printf("clock %lu kHz, card %s\n",
               (unsigned long)esdhc.base_clock / 1000,
               sd_ypr0n_inserted() ? "in" : "not in");
    if (!esdhc.usable || !sd_ypr0n_inserted())
        return -1;

    struct test_fs fs;
    bool fs_ok = test_find_fs(&fs);
    const tCardInfo *card = card_get_info_target(0);
    if (!card->initialized)
    {
        con_printf("the card does not answer\n");
        return -1;
    }

    con_printf("card %02x %c%c %c%c%c%c%c, %lu MB\n", (int)(card->cid[0] >> 24),
               (int)(card->cid[0] >> 16) & 0xff, (int)(card->cid[0] >> 8) & 0xff,
               (int)card->cid[0] & 0xff, (int)(card->cid[1] >> 24),
               (int)(card->cid[1] >> 16) & 0xff, (int)(card->cid[1] >> 8) & 0xff,
               (int)card->cid[1] & 0xff,
               (unsigned long)(card->numblocks / 2048));

    /* checksums are worth something without a file system too */
    uint32_t pieces[TEST_PIECES] = { 0, TEST_SECTORS };
    if (fs_ok)
    {
        pieces[0] = fs.start;
        pieces[1] = fs.data;
        test_list_root(&fs);
    }
    else
        con_printf("no FAT32 found\n");

    uint32_t crcs[TEST_PIECES], again[TEST_PIECES];
    if (test_pass(pieces, 0, crcs))
        return -1;

    int rc = 0;
    if (test_pass(pieces, 1, again) || memcmp(crcs, again, sizeof(crcs)))
    {
        con_printf("odd addresses: FAILED\n");
        rc = -1;
    }

    /* Only a trial: Rockbox uses it when built with YPR0N_SD_HIGH_SPEED */
    sd_ypr0n_allow_high_speed(true);
    if (test_pass(pieces, 0, again) || memcmp(crcs, again, sizeof(crcs)))
        con_printf("high speed: FAILED, do not use\n");
    else if (esdhc.bus_clock <= SDMMC_BUS_CLOCK_DEFAULT)
        con_printf("this card has no high speed\n");
    else
        con_printf("high speed: good\n");
    sd_ypr0n_allow_high_speed(false);

    con_printf("commands refused: %u\n", esdhc.refused);
    return esdhc.refused ? -1 : rc;
}
#endif /* BOOTLOADER */
