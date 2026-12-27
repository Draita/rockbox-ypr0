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
 * microSD slot of the YP-R0: eSDHC1 of the i.MX37, below the common
 * sdmmc_host layer. READ ONLY: esdhc_issue() is the only place which can
 * send a command to the card and it knows no command that changes one.
 *
 * Built with YPR0N_SD_WRITE it knows two, CMD24 and CMD25, and sends them
 * only for the sectors which sd-guard.c has just allowed.
 *
 * The data is moved by the CPU. Samsung's kernel does not use the DMA
 * inside the controller either (it uses SDMA, quirk 0x20000 at c0155d14);
 * without DMA there is no cache to maintain and no alignment to respect,
 * and the controller stops the card's clock while its buffer is full.
 *
 * Three ways to read faster or with less work, each a define of its own and
 * none of them for writing, which always goes at 25 MHz or less by the CPU:
 * YPR0N_SD_IRQ         sleep while the card is looking for the data
 * YPR0N_SD_DMA         the SDMA moves it, as under Linux; includes the first
 * YPR0N_SD_HIGH_SPEED  up to 50 MHz
 * The last two have to pass check_card() each time a card is started, and are
 * off until the next start of Rockbox after the first thing that goes wrong.
 *
 * Nothing here switches the card's supply. Samsung's kernel has no
 * regulator for the slot either (power_mmc is 0, platform data c022ea4c).
 */

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "string.h"
#include <stdio.h>
#include "logf.h"
#include "imx37.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"
#include "sdmmc_host.h"
#include "sdmmc_poll.h"
#include "sd-target.h"
#ifdef HAVE_SUSPEND
#include "mv.h"
#include "ramlog.h"
#endif

#include "guarded_writes.h"

#if defined(YPR0N_SD_DMA) && !defined(YPR0N_SD_IRQ)
#define YPR0N_SD_IRQ
#endif
#ifdef YPR0N_SD_IRQ
#include "semaphore.h"
#include "tzic-imx37.h"
#endif
#ifdef YPR0N_SD_DMA
#include "mmu-imx37.h"
#include "sdma-imx37.h"
#endif
#include "ramlog.h"
#ifdef SDMMC_HOST_CHECK_CARD
#include "crc32.h"
#endif

#if defined(HAVE_GUARDED_WRITES) && defined(BOOTLOADER) && !defined(YPR0N_MENU)
#error "The test program does not write"
#endif
#include "esdhc-imx37-internal.h"

struct sdmmc_host sd_host;
static struct sdmmc_poll sd_poll;

bool sd_ypr0n_inserted(void)
{
    /* GPIO2_27, low with a card; as Samsung (c002732c) */
    return !gpio_read(2, 27);
}

#ifdef SDMMC_HOST_CHECK_CARD
/** The check of the fast ways **/

/* The same 128 kB of the card each time, in a few short commands and a long one.
 * The CRC of every block is kept: no two may be equal, or blocks in the wrong
 * place would not be seen. */
#define CHECK_SHORT         8
#define CHECK_SHORT_BLOCKS  8
#define CHECK_GUARD         CACHEALIGN_SIZE

static uint8_t check_buf[CHECK_GUARD + MAX_BLOCKS * SD_BLOCK_SIZE +
                         CHECK_GUARD] CACHEALIGN_ATTR;
static uint32_t check_crc[MAX_BLOCKS];
static uint32_t check_start;

/* To check_buf + CHECK_GUARD - odd, and not a byte beside it */
static bool check_command(uint32_t start, int blocks, int odd)
{
    uint8_t *buf = check_buf + CHECK_GUARD - odd;
    const size_t size = blocks * SD_BLOCK_SIZE;
    uint8_t *end = check_buf + CHECK_GUARD + size + CHECK_GUARD;
    struct sdmmc_host_response resp;
    struct sdmmc_host_command cmd =
    {
        .command   = blocks > 1 ? SD_READ_MULTIPLE_BLOCK
                                : SD_READ_SINGLE_BLOCK,
        /* as sdmmc_host_transfer(): is_hcs_card is also set for small cards */
        .argument  = start * (sd_host.cardinfo.sd2plus ? 1 : SD_BLOCK_SIZE),
        .flags     = SDMMC_RESP_SHORT | SDMMC_DATA_READ,
        .nr_blocks = blocks,
        .block_len = SD_BLOCK_SIZE,
        .buffer    = buf,
    };
    const struct sdmmc_host_command stop =
    {
        .command = SD_STOP_TRANSMISSION,
        .flags   = SDMMC_RESP_SHORT | SDMMC_RESP_BUSY,
    };

    memset(check_buf, 0xa5, end - check_buf);
    commit_discard_dcache_range(check_buf, end - check_buf);
    if (esdhc_submit_command(NULL, &cmd, &resp) ||
        (resp.data[0] & SD_R1_CARD_ERROR))
        return false;
    if (blocks > 1 && (esdhc_submit_command(NULL, &stop, &resp) ||
                       (resp.data[0] & SD_R1_CARD_ERROR)))
        return false;

    for (const uint8_t *p = check_buf; p < buf; p++)
        if (*p != 0xa5)
            return false;
    for (const uint8_t *p = buf + size; p < end; p++)
        if (*p != 0xa5)
            return false;
    return true;
}

static uint32_t check_block(int block, int odd)
{
    return crc_32r(check_buf + CHECK_GUARD - odd + block * SD_BLOCK_SIZE,
                   SD_BLOCK_SIZE, 0xffffffff);
}

/* Is that what was there before? */
static bool check_same(int first, int blocks, int odd)
{
    if (!check_command(check_start + first, blocks, odd))
        return false;
    for (int i = 0; i < blocks; i++)
        if (check_block(i, odd) != check_crc[first + i])
            return false;
    return true;
}

static bool check_read(int odd)
{
    for (int i = 0; i < CHECK_SHORT; i++)
        if (!check_same(i * CHECK_SHORT_BLOCKS, CHECK_SHORT_BLOCKS, i & 1))
            return false;
    return check_same(0, MAX_BLOCKS, odd);
}

/* Where the first FAT starts, or 0. false if the card can't be read. */
static bool check_find_fat(uint32_t *fat, uint32_t *data)
{
    const uint8_t *b = check_buf + CHECK_GUARD;
    uint32_t start = 0;

    *fat = *data = 0;
    for (int i = 0; i < 2; i++)
    {
        if (!check_command(start, 1, 0))
            return false;
        if (!memcmp(b + 82, "FAT32", 5))
        {
            *fat = start + (b[14] | b[15] << 8);
            *data = *fat + b[16] * load_le32(b + 36);
            break;
        }
        start = load_le32(b + 446 + 8);     /* the first partition */
        if (start >= sd_host.cardinfo.numblocks)
            break;
    }
    return true;
}

/* Reads the 128 kB for the first time, by the CPU at 25 MHz: the start of the
 * FAT, or of the files, or somewhere on the card. *good if all blocks differ;
 * without it the place is still good enough to try another clock. */
static bool check_reference(bool *good, bool search)
{
    const uint32_t all = sd_host.cardinfo.numblocks;
    uint32_t place[7];

    *good = false;
    if (!check_find_fat(&place[0], &place[1]))
        return false;
    for (int i = 2; i < 7; i++)
        place[i] = all / 8 * (i - 1);

    bool done = false;
    for (int i = 0; i < 7 && !done; i++)
    {
        if (!place[i] || place[i] >= all || all - place[i] < MAX_BLOCKS)
            continue;
        check_start = place[i];
        if (!check_command(check_start, MAX_BLOCKS, 0))
            return false;
        *good = true;
        for (int j = 0; j < MAX_BLOCKS; j++)
        {
            check_crc[j] = check_block(j, 0);
            for (int k = 0; k < j && *good; k++)
                if (check_crc[k] == check_crc[j])
                    *good = false;
        }
        done = *good || !search;
    }
    return true;
}

/* A new card, or one that was started over. First as always, then with the
 * SDMA, then faster. Not good starts it over once more, without. */
static int esdhc_check_card(void *controller)
{
    (void)controller;
    bool good = false, search = false;
    int rc = SDMMC_STATUS_OK;
#ifdef YPR0N_SD_HIGH_SPEED
    const bool fast = esdhc.bus_clock > SDMMC_BUS_CLOCK_DEFAULT;
    if (fast)
        esdhc_set_clock(SDMMC_BUS_CLOCK_DEFAULT);
#endif
#ifdef YPR0N_SD_DMA
    const bool dma = search = esdhc.dma;
    esdhc.dma = false;
#endif

    if (!sd_host.is_hcs_card)
    {
        const struct sdmmc_host_command cmd =
        {
            .command  = SD_SET_BLOCKLEN,
            .argument = SD_BLOCK_SIZE,
            .flags    = SDMMC_RESP_SHORT,
        };
        rc = esdhc_submit_command(NULL, &cmd, NULL);
    }
    if (!rc && !check_reference(&good, search))
        rc = SDMMC_STATUS_ERROR;
#ifdef YPR0N_SD_DMA
    esdhc.dma = dma;
    if (!rc && dma && !good)
    {
        ramlog_puts("sd: nothing to check the DMA with");
        esdhc_dma_stop(true);
    }
    else if (!rc && dma && !check_read(1))
    {
        rc = SDMMC_STATUS_ERROR;
        if (sd_ypr0n_inserted() && esdhc.dma)
        {
            ramlog_puts("sd: wrong data by DMA");
            esdhc_dma_stop(true);
        }
    }
#endif
#ifdef YPR0N_SD_HIGH_SPEED
    if (!rc && fast)
    {
        esdhc_set_clock(SDMMC_BUS_CLOCK_HS);
        esdhc.fast = true;
        if (!check_read(0))
        {
            rc = SDMMC_STATUS_ERROR;
            if (sd_ypr0n_inserted() && sd_host.config.bus_clock_hs)
            {
                sd_host.config.bus_clock_hs = 0;
                ramlog_puts("sd: wrong data at high speed");
            }
        }
    }
#endif
    if (!rc)
        ramlog_printf("sd: %lu kHz%s", (unsigned long)esdhc.bus_clock / 1000,
#ifdef YPR0N_SD_DMA
                      esdhc.dma ? ", DMA" :
#endif
                      "");
    return rc;
}
#endif /* SDMMC_HOST_CHECK_CARD */

/** Rockbox **/

static const struct sdmmc_controller_ops esdhc_ops =
{
#ifdef SDMMC_HOST_CHECK_CARD
    .check_card         = esdhc_check_card,
#endif
    .set_power_enabled  = esdhc_set_power_enabled,
    .set_bus_width      = esdhc_set_bus_width,
    .set_bus_clock      = esdhc_set_bus_clock,
    .submit_command     = esdhc_submit_command,
    .abort_command      = esdhc_abort_command,
};

/*
 * Samsung's system never drove the slot above 18 MHz, though its driver would
 * have gone up to 52 (platform data c022ea58) had the clock before it been
 * faster. On the player stage_sd() read 8 MB at 47.5 MHz without an error.
 */
#ifdef YPR0N_SD_HIGH_SPEED
#define HIGH_SPEED_CLOCK    SDMMC_BUS_CLOCK_HS
#else
#define HIGH_SPEED_CLOCK    0
#endif

static const struct sdmmc_host_config sd_config INITDATA_ATTR =
{
    .type           = STORAGE_SD_BIT,
    .bus_voltages   = SDMMC_BUS_VOLTAGE_3V2_3V3 | SDMMC_BUS_VOLTAGE_3V3_3V4,
    .bus_widths     = SDMMC_BUS_WIDTH_1BIT | SDMMC_BUS_WIDTH_4BIT,
    .bus_clock_max  = SDMMC_BUS_CLOCK_DEFAULT,
    .bus_clock_hs   = HIGH_SPEED_CLOCK,
    .max_nr_blocks  = MAX_BLOCKS,
    .is_removable   = true,
};

/* Give the controller a clock. False if there is none to be had. */
static bool esdhc_clock_init(void)
{
    esdhc_read_base_clock();

    /*
     * Samsung's kernel switches the card's clock off after each request, and
     * PLL3 with it if nobody else needs it (c0155324). PLLs are not ours to
     * start: use PLL2 then, which runs the memory. Only the selector and the
     * divider of eSDHC1 change, while its clock is off.
     */
    if (!esdhc.base_clock)
        esdhc_set_base_clock(1, SDMMC_BUS_CLOCK_DEFAULT);
    if (!esdhc.base_clock)
        return false;

    /* All that the kernel's esdhc_clk depends on (its table at 0xc022acd0) and
     * that can be off. It switches TMAX2 off again after every request. */
    ccm_gate(CG_SPBA, true);
    ccm_gate(CG_TMAX2, true);
    ccm_gate(CG_SDHC1_IPG, true);
    ccm_gate(CG_SDHC1, true);
    return true;
}

/* A bump can open the contact for a moment. Everything runs from the card, so
 * it is only gone when it is gone twice in a row, 300 ms apart. */
static bool poll_inserted(void)
{
    static bool last;
    bool now = sd_ypr0n_inserted(), present = now || last;

    last = now;
    return present;
}

void sdmmc_host_target_init(void)
{
    /* All as Samsung's gpio_sdhc_active() (c0026dd8) */
    iomux_set(PAD_SD1_CLK, IOMUX_ALT0 | IOMUX_SION, 0x20d7);
    iomux_set(PAD_SD1_CMD, IOMUX_ALT0 | IOMUX_SION, 0x21d7);
    iomux_set(PAD_SD1_DATA0, IOMUX_ALT0, 0x21d7);
    iomux_set(PAD_SD1_DATA1, IOMUX_ALT0, 0x21d7);
    iomux_set(PAD_SD1_DATA2, IOMUX_ALT0, 0x21d7);
    iomux_set(PAD_SD1_DATA3, IOMUX_ALT0, 0x21d7);
    /* and its card detect (c0026fbc) */
    iomux_set(PAD_UART1_CTS, IOMUX_ALT4, 0x0005);
    gpio_dir(2, 27, false);

    /* Without a clock an access to the controller may hang the bus */
    esdhc.usable = esdhc_clock_init();
    if (esdhc.usable)
        esdhc_reset(SYSCTL_RESET_ALL);
#ifdef YPR0N_SD_IRQ
    semaphore_init(&esdhc_wakeup, 1, 0);
    if (esdhc.usable)
        tzic_enable_int(INT_SDHC1, INT_PRIO_DEFAULT, esdhc_isr);
#endif
#ifdef YPR0N_SD_DMA
    if (esdhc.usable)
        esdhc_dma_init();
#endif

    sdmmc_host_init(&sd_host, &sd_config, &esdhc_ops, NULL);
    sdmmc_host_init_medium_present(&sd_host, sd_ypr0n_inserted());

    sdmmc_poll_init(&sd_poll, &sd_host, poll_inserted);
    sdmmc_poll_start(&sd_poll);
}

#ifdef HAVE_SUSPEND
void sd_ypr0n_suspend(void)
{
    mutex_lock(&sd_host.lock);
}

/* Without power a card forgets that it was initialised, and its address. Only
 * one that was in the slot all the time answers to that. */
static bool same_card(void)
{
    const struct sdmmc_host_command cmd =
    {
        .command  = SD_SEND_STATUS,
        .argument = sd_host.cardinfo.rca,
        .flags    = SDMMC_RESP_SHORT,
    };
    struct sdmmc_host_response resp;

    return sd_host.initialized && !sd_host.need_reset && sd_ypr0n_inserted() &&
           esdhc_submit_command(NULL, &cmd, &resp) == SDMMC_STATUS_OK &&
           (resp.data[0] >> 9 & 0xf) == 4; /* "tran": selected, ready */
}

#ifdef HAVE_GUARDED_WRITES
/* Its number as well. A card only tells it while it isn't selected. */
static bool same_cid(void)
{
    struct sdmmc_host_command cmd =
    {
        .command = SD_SELECT_CARD, .argument = 0, .flags = SDMMC_RESP_NONE,
    };
    struct sdmmc_host_response cid;

    if (esdhc_submit_command(NULL, &cmd, NULL))
        return false;
    cmd.command = SD_SEND_CID;
    cmd.argument = sd_host.cardinfo.rca;
    cmd.flags = SDMMC_RESP_LONG;
    if (esdhc_submit_command(NULL, &cmd, &cid) ||
        memcmp(cid.data, sd_host.cardinfo.cid, sizeof(sd_host.cardinfo.cid)))
        return false;
    cmd.command = SD_SELECT_CARD;
    cmd.flags = SDMMC_RESP_SHORT | SDMMC_RESP_BUSY;
    return esdhc_submit_command(NULL, &cmd, NULL) == SDMMC_STATUS_OK &&
           same_card();
}
#endif

void sd_ypr0n_resume(void)
{
    bool same = same_card();
#ifdef HAVE_GUARDED_WRITES
    if (same && sdguard_on_nowait())
        same = same_cid();
    mutex_unlock(&sd_host.lock);
    sdguard_resume(same);
#else
    mutex_unlock(&sd_host.lock);
#endif
    ramlog_printf("sd: %s after sleep", same ? "same card" :
                  sd_ypr0n_inserted() ? "card was changed" : "no card");
    if (same)
        return;

    /* The poll announces what is there now, after this */
    int oldlevel = disable_irq_save();
    sd_poll.is_inserted = false;
    sdmmc_host_set_medium_present(&sd_host, false);
    restore_irq(oldlevel);

    for (int i = 0; i < HZ && volume_ismounted(IF_MV(0)); i++)
        sleep(1);
}

bool sd_ypr0n_resume_busy(void)
{
    return sd_ypr0n_inserted() && !volume_ismounted(IF_MV(0));
}
#endif /* HAVE_SUSPEND */

uint32_t sd_ypr0n_bus_clock(void)
{
    return esdhc.bus_clock;
}

void sd_ypr0n_allow_high_speed(bool allow)
{
    sd_enable(false);
    sd_host.config.bus_clock_hs = allow ? SDMMC_BUS_CLOCK_HS : 0;
    sd_enable(true);
}

unsigned int sd_ypr0n_errors(void)
{
    return esdhc.errors;
}

