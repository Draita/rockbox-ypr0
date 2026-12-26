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

#if defined(HAVE_GUARDED_WRITES) && defined(BOOTLOADER)
#error "The test program does not write"
#endif

/* Controller registers, all accessed as 32 bits */
#define ESDHC(off)          REG32(SDHC1_BASE_ADDR + (off))
#define ESDHC_BLKATTR       ESDHC(0x04)
#define ESDHC_CMDARG        ESDHC(0x08)
#define ESDHC_XFERTYP       ESDHC(0x0c) /* writing it sends the command */
#define ESDHC_CMDRSP(n)     ESDHC(0x10 + 4 * (n))
#define ESDHC_DATPORT       ESDHC(0x20)
#define ESDHC_PRSSTAT       ESDHC(0x24)
#define ESDHC_PROCTL        ESDHC(0x28)
#define ESDHC_SYSCTL        ESDHC(0x2c)
#define ESDHC_IRQSTAT       ESDHC(0x30)
#define ESDHC_IRQSTATEN     ESDHC(0x34)
#define ESDHC_IRQSIGEN      ESDHC(0x38)
#define ESDHC_WML           ESDHC(0x44)

#define XFER_BLOCK_COUNT    0x00000002
#define XFER_READ           0x00000010
#define XFER_MULTI          0x00000020
#define XFER_RESP_LONG      (1 << 16)
#define XFER_RESP_SHORT     (2 << 16)
#define XFER_RESP_BUSY      (3 << 16)
#define XFER_CHECK_CRC      (1 << 19)
#define XFER_CHECK_INDEX    (1 << 20)
#define XFER_DATA           (1 << 21)

#define PRS_CMD_INHIBIT     (1 << 0)
#define PRS_DATA_INHIBIT    (1 << 1)
#define PRS_DATA_ACTIVE     (1 << 2)
#define PRS_WRITE_READY     (1 << 10)
#define PRS_READ_READY      (1 << 11)
#define PRS_DAT0_HIGH       (1 << 24)

#define PROCTL_WIDTH_MASK   0x00000006
#define PROCTL_WIDTH_4BIT   0x00000002

#define SYSCTL_CLOCK_MASK   0x0000ffff
#define SYSCTL_TIMEOUT_MASK 0x000f0000
#define SYSCTL_TIMEOUT_MAX  0x000e0000
#define SYSCTL_RESET_ALL    (1 << 24)
#define SYSCTL_RESET_CMD    (1 << 25)
#define SYSCTL_RESET_DATA   (1 << 26)
#define SYSCTL_INIT_CLOCKS  (1 << 27)   /* 80 clocks for a new card */

#define IRQ_CMD_DONE        0x00000001
#define IRQ_DATA_DONE       0x00000002
#define IRQ_WRITE_READY     0x00000010
#define IRQ_CMD_TIMEOUT     0x00010000
#define IRQ_CMD_BAD         0x000e0000  /* CRC, end bit, index */
#define IRQ_CMD_ERRORS      (IRQ_CMD_TIMEOUT | IRQ_CMD_BAD)
#define IRQ_DATA_TIMEOUT    0x00100000
#define IRQ_DATA_BAD        0x00600000  /* CRC, end bit */
#define IRQ_DATA_ERRORS     (IRQ_DATA_TIMEOUT | IRQ_DATA_BAD)
/* As Samsung's kernel (c015463c) */
#define IRQ_WATCHED         0x107f003b

/* Clock control module and PLLs, only the fields of eSDHC1 are changed */
#define CCM_CSCMR1          REG32(CCM_BASE_ADDR + 0x34)
#define CSCMR1_SEL_SHIFT    20
#define CSCMR1_SEL_MASK     (3 << CSCMR1_SEL_SHIFT)
#define CCM_CSCDR1          REG32(CCM_BASE_ADDR + 0x3c)
#define CSCDR1_PRED_SHIFT   16
#define CSCDR1_PODF_SHIFT   11
#define CSCDR1_DIV_MASK     ((7 << CSCDR1_PRED_SHIFT) | (7 << CSCDR1_PODF_SHIFT))
#define PLL_CTL(n)          REG32(PLL1_BASE_ADDR + 0x4000 * (n))
#define PLL_CTL_LOCKED      (1 << 0)
#define PLL_CTL_ENABLED     (1 << 5)
#define OSC_HZ              24000000

/* Time limits in microseconds */
#define LIMIT_RESET         100000
#define LIMIT_IDLE          500000  /* 500 ms as Samsung (c0154718) */
#define LIMIT_COMMAND       20000
#define LIMIT_DATA          500000  /* a card may take 100 ms */
#define LIMIT_BUSY          500000
#define LIMIT_WRITE_BUSY    1000000 /* the standard has 250 or 500 ms */
#define LIMIT_STORING       (10*HZ) /* before it is started over; in ticks */
/* From here on other threads run while waiting */
#define PATIENCE            200

/* 128 kB at most between two chances to retry */
#define MAX_BLOCKS          256

static struct sdmmc_host sd_host;
static struct sdmmc_poll sd_poll;

static struct
{
    bool usable;            /* the controller has a clock and was reset */
    volatile bool abort;    /* the card was removed */
    bool app_command;       /* the card took CMD55 just now */
    uint32_t base_clock;    /* what the CCM feeds the controller, in Hz */
    uint32_t bus_clock;
    unsigned int refused;   /* commands the read-only guard stopped */
    unsigned int errors;    /* commands which failed */
#ifdef HAVE_GUARDED_WRITES
    bool storing;           /* there was a write, and the card has not told
                               that it is done with it */
    int way;                /* how to write, in ways[] */
#endif
} esdhc;

#ifdef HAVE_GUARDED_WRITES
/* Ways to write, the best one first. sdguard_start() takes the first which
 * works with this card. Nobody has seen the others being needed yet. */
static const struct
{
    uint32_t max_clock;
    uint16_t blocks;        /* with one command */
    uint8_t watermark;      /* words that fit when the controller asks */
} ways[SD_WRITE_WAYS] =
{
    { SDMMC_BUS_CLOCK_DEFAULT, MAX_BLOCKS, 128 },
    { 12000000,                MAX_BLOCKS, 128 },
    { SDMMC_BUS_CLOCK_DEFAULT, 1,          128 },
    { 12000000,                1,          128 },
    { 12000000,                1,          16 },
};

/* The first thing that went wrong in each way */
static struct
{
    bool failed;
    uint8_t command;
    int8_t rc;
    uint16_t block;
    uint32_t irqstat, prsstat, r1;
} trouble[SD_WRITE_WAYS];
static int write_block;     /* how far the last write got */
static uint32_t write_r1;   /* the last answer to CMD13 */
#endif

bool sd_ypr0n_inserted(void)
{
    /* GPIO2_27, low with a card; as Samsung (c002732c) */
    return !gpio_read(2, 27);
}

/** Waiting **/

/*
 * One step of a wait loop. False when the time is up or the card is gone.
 * The time is counted in delays, so that the limit also holds when the tick
 * does not run, and in ticks once other threads get to run in between.
 */
struct patience
{
    unsigned int waited, limit;
    long end;
};

static void patience_start(struct patience *p, unsigned int limit_us)
{
    p->waited = 0;
    p->limit = limit_us;
    p->end = current_tick + limit_us / (1000000 / HZ) + 2;
}

static bool patience_wait(struct patience *p, bool may_yield)
{
    if (p->waited >= p->limit || esdhc.abort)
        return false;

    if (p->waited++ >= PATIENCE && may_yield)
    {
        if (!sd_ypr0n_inserted() || TIME_AFTER(current_tick, p->end))
            return false;
        yield();
    }

    udelay(1);
    return true;
}

static bool wait_present(uint32_t mask, uint32_t value, unsigned int limit_us)
{
    struct patience p;
    patience_start(&p, limit_us);

    while ((ESDHC_PRSSTAT & mask) != value)
        if (!patience_wait(&p, true))
            return false;

    return true;
}

/** Controller **/

static bool esdhc_reset(uint32_t what)
{
    struct patience p = { .limit = LIMIT_RESET };
    bool aborted = esdhc.abort;

    esdhc.abort = false;    /* a reset after a removal has to finish too */
    ESDHC_SYSCTL |= what;

    bool ok = true;
    while (ok && (ESDHC_SYSCTL & what))
        ok = patience_wait(&p, false);

    /* A reset changes these (comment in mx_sdhci.c). Without interrupts:
     * the driver looks at the status itself. */
    ESDHC_IRQSIGEN = 0;
    ESDHC_IRQSTATEN = IRQ_WATCHED;
    ESDHC_IRQSTAT = 0xffffffff;

    if (aborted)
        esdhc.abort = true;
    if (!ok)
        esdhc.usable = false;
    return ok;
}

/* Clock which reaches the eSDHC1 divider for a setting of its selector, 0
 * if that does not run */
static uint32_t source_rate(int sel)
{
    if (sel == 3)
        return OSC_HZ;
    if (~PLL_CTL(sel) & (PLL_CTL_ENABLED | PLL_CTL_LOCKED))
        return 0;
    return ccm_get_pll(sel + 1);
}

static void read_base_clock(void)
{
    uint32_t div = CCM_CSCDR1;
    int sel = (CCM_CSCMR1 & CSCMR1_SEL_MASK) >> CSCMR1_SEL_SHIFT;

    esdhc.base_clock = source_rate(sel) /
        ((((div >> CSCDR1_PRED_SHIFT) & 7) + 1) *
         (((div >> CSCDR1_PODF_SHIFT) & 7) + 1));
}

/* Set eSDHC1's own divider to the fastest clock not above max */
static void set_base_clock(int sel, uint32_t max)
{
    uint32_t rate = source_rate(sel);
    int best = 65, best_pred = 8, best_podf = 8;

    for (int pred = 1; pred <= 8; pred++)
        for (int podf = 1; podf <= 8; podf++)
            if (pred * podf < best && rate / (pred * podf) <= max)
            {
                best = pred * podf;
                best_pred = pred;
                best_podf = podf;
            }

    /* the divider first: the clock may be slow for a moment, never fast,
     * when coming from a slower source */
    CCM_CSCDR1 = (CCM_CSCDR1 & ~CSCDR1_DIV_MASK) |
                 ((best_pred - 1) << CSCDR1_PRED_SHIFT) |
                 ((best_podf - 1) << CSCDR1_PODF_SHIFT);
    CCM_CSCMR1 = (CCM_CSCMR1 & ~CSCMR1_SEL_MASK) | (sel << CSCMR1_SEL_SHIFT);
    read_base_clock();
}

static void esdhc_set_bus_clock(void *controller, uint32_t freq)
{
    (void)controller;
    if (!esdhc.usable)
        return;

#ifdef HAVE_GUARDED_WRITES
    freq = MIN(freq, ways[esdhc.way].max_clock);
#endif

    /*
     * MBoot leaves 216 MHz / 12 = 18 MHz (CSCDR1 = 0x01450b21 at 0x700) and
     * Samsung's kernel does not change it, so that is the fastest the card
     * ran so far. Only high speed needs the divider changed.
     */
    if (freq > SDMMC_BUS_CLOCK_DEFAULT)
        set_base_clock((CCM_CSCMR1 & CSCMR1_SEL_MASK) >> CSCMR1_SEL_SHIFT, freq);

    /* the bus clock is the base clock / prescaler / (1..16) */
    unsigned int prescaler = 1, divider;
    for (;;)
    {
        divider = (esdhc.base_clock / prescaler + freq - 1) / freq;
        if (divider <= 16 || prescaler == 256)
            break;
        prescaler *= 2;
    }
    divider = MIN(MAX(divider, 1), 16);

    ESDHC_SYSCTL &= ~SYSCTL_CLOCK_MASK;
    ESDHC_SYSCTL |= ((prescaler / 2) << 8) | ((divider - 1) << 4);
    esdhc.bus_clock = esdhc.base_clock / prescaler / divider;
    udelay(10000);      /* as Samsung (c0155018) */
}

static void esdhc_set_bus_width(void *controller, uint32_t width)
{
    (void)controller;
    if (!esdhc.usable)
        return;

    ESDHC_PROCTL = (ESDHC_PROCTL & ~PROCTL_WIDTH_MASK) |
                   (width == SDMMC_BUS_WIDTH_4BIT ? PROCTL_WIDTH_4BIT : 0);
}

/* The supply stays on: only the controller starts over */
static void esdhc_set_power_enabled(void *controller, bool enable)
{
    (void)controller;
    if (!esdhc.usable)
        return;

    esdhc.app_command = false;
    if (!enable)
    {
        esdhc_reset(SYSCTL_RESET_ALL);
        return;
    }

    /* a new card wants 74 clocks before its first command */
    esdhc.abort = false;
    struct patience p = { .limit = LIMIT_COMMAND };
    ESDHC_SYSCTL |= SYSCTL_INIT_CLOCKS;
    while ((ESDHC_SYSCTL & SYSCTL_INIT_CLOCKS) && patience_wait(&p, false));
    udelay(1000);
}

static void esdhc_abort_command(void *controller)
{
    (void)controller;
    /* cleared when the next card is started */
    esdhc.abort = true;
}

/** Commands **/

#ifdef HAVE_GUARDED_WRITES
static struct
{
    uint32_t start, end;
    bool sector_address;
} pass;

void sdmmc_host_write_pass(uint32_t start, int count, bool sector_address)
{
    pass.sector_address = sector_address;
    pass.start = start;
    pass.end = count > 0 ? start + count : 0;
}

int sdmmc_host_write_blocks(void)
{
    return ways[esdhc.way].blocks;
}

void sd_ypr0n_set_write_way(int way)
{
    mutex_lock(&sd_host.lock);
    if (way != esdhc.way && way >= 0 && way < SD_WRITE_WAYS)
    {
        esdhc.way = way;
        sd_host.need_reset = true;  /* and with it the clock */
    }
    mutex_unlock(&sd_host.lock);
}

static void note_trouble(int command, int rc)
{
    if (trouble[esdhc.way].failed)
        return;
    trouble[esdhc.way].failed = true;
    trouble[esdhc.way].command = command;
    trouble[esdhc.way].rc = rc;
    trouble[esdhc.way].block = write_block;
    trouble[esdhc.way].irqstat = ESDHC_IRQSTAT;
    trouble[esdhc.way].prsstat = ESDHC_PRSSTAT;
    trouble[esdhc.way].r1 = write_r1;
}

bool sd_ypr0n_write_trouble(int way, char *buf, size_t len)
{
    if (!trouble[way].failed)
        return false;
    snprintf(buf, len, "%d c%d e%d b%d %08lx %08lx %lx", way,
             trouble[way].command, -trouble[way].rc, trouble[way].block,
             (unsigned long)trouble[way].irqstat,
             (unsigned long)trouble[way].prsstat,
             (unsigned long)trouble[way].r1);
    return true;
}

/* CMD24 and CMD25, for sectors which there is a pass for */
static bool command_may_write(const struct sdmmc_host_command *cmd)
{
    uint32_t start = cmd->argument;

    if (!sdguard_on() || cmd->block_len != SD_BLOCK_SIZE ||
        SDMMC_DATA_DIR(cmd->flags) != SDMMC_DATA_WRITE ||
        cmd->command != (cmd->nr_blocks > 1 ? SD_WRITE_MULTIPLE_BLOCK
                                            : SD_WRITE_BLOCK))
        return false;

    if (!pass.sector_address)
    {
        if (start % SD_BLOCK_SIZE)
            return false;
        start /= SD_BLOCK_SIZE;
    }
    return pass.end && start >= pass.start && start < pass.end &&
           (uint32_t)cmd->nr_blocks <= pass.end - start;
}
#endif /* HAVE_GUARDED_WRITES */

/*
 * The commands a reader needs. Everything else, all writing, erasing and
 * locking commands among them, is unknown here, and so is any data to the
 * card. app: the card takes the command as an ACMD.
 */
static bool command_only_reads(const struct sdmmc_host_command *cmd, bool app)
{
    if (SDMMC_DATA_DIR(cmd->flags) == SDMMC_DATA_WRITE)
        return false;

    if (app)
    {
        switch (cmd->command)
        {
        case SD_GO_IDLE_STATE:
        case SD_SET_BUS_WIDTH:
        case SD_APP_OP_COND:
        case SD_APP_CMD:
            return !SDMMC_DATA_PRESENT(cmd->flags);
        default:
            return false;
        }
    }

    switch (cmd->command)
    {
    case SD_GO_IDLE_STATE:
    case SD_ALL_SEND_CID:
    case SD_SEND_RELATIVE_ADDR:
    case SD_SELECT_CARD:
    case SD_SEND_IF_COND:
    case SD_SEND_CSD:
    case SD_SEND_CID:
    case SD_STOP_TRANSMISSION:
    case SD_SEND_STATUS:
    case SD_SET_BLOCKLEN:
    case SD_APP_CMD:
        return !SDMMC_DATA_PRESENT(cmd->flags);

    case SD_READ_SINGLE_BLOCK:
    case SD_READ_MULTIPLE_BLOCK:
        return SDMMC_DATA_PRESENT(cmd->flags);

    case SD_SWITCH_FUNC:
        /* only the access mode, normal or high speed */
        return SDMMC_DATA_PRESENT(cmd->flags) &&
               (cmd->argument & 0x7ffffffe) == 0x00fffff0;

    default:
        return false;
    }
}

/*
 * The only place which sends a command: nothing else may write
 * ESDHC_XFERTYP. The read-only rule is enforced here and not above, so that
 * no caller, retry or memory error in a caller's state gets around it.
 */
static bool esdhc_issue(const struct sdmmc_host_command *cmd)
{
    const bool app = esdhc.app_command;

    if (!command_only_reads(cmd, app)
#ifdef HAVE_GUARDED_WRITES
        && (app || !command_may_write(cmd))
#endif
       )
    {
        esdhc.refused++;
        logf("sd: refused %scmd%d", app ? "a" : "", cmd->command);
        return false;
    }

    uint32_t xfer = (uint32_t)cmd->command << 24;

    switch (SDMMC_RESP_LENGTH(cmd->flags))
    {
    case SDMMC_RESP_LONG:
        xfer |= XFER_RESP_LONG | XFER_CHECK_CRC;
        break;
    case SDMMC_RESP_SHORT:
        xfer |= (cmd->flags & SDMMC_RESP_BUSY) ? XFER_RESP_BUSY
                                               : XFER_RESP_SHORT;
        if (!(cmd->flags & SDMMC_RESP_NOCRC))
            xfer |= XFER_CHECK_CRC | XFER_CHECK_INDEX;
        break;
    }

    if (SDMMC_DATA_PRESENT(cmd->flags))
    {
        xfer |= XFER_DATA | XFER_READ | XFER_BLOCK_COUNT;
#ifdef HAVE_GUARDED_WRITES
        if (SDMMC_DATA_DIR(cmd->flags) == SDMMC_DATA_WRITE)
            xfer &= ~XFER_READ;
#endif
        if (cmd->nr_blocks > 1)
            xfer |= XFER_MULTI;
    }

    esdhc.app_command = false;
#ifdef HAVE_GUARDED_WRITES
    if (SDMMC_DATA_DIR(cmd->flags) == SDMMC_DATA_WRITE &&
        SDMMC_DATA_PRESENT(cmd->flags))
        esdhc.storing = true;
    else if (cmd->command == SD_GO_IDLE_STATE)
        esdhc.storing = false;
#endif
    ESDHC_CMDARG = cmd->argument;
    ESDHC_XFERTYP = xfer;
    return true;
}

static void read_fifo(uint8_t *buf, unsigned int len)
{
    if ((uintptr_t)buf & 3)
    {
        for (; len; len -= 4, buf += 4)
        {
            uint32_t word = ESDHC_DATPORT;
            memcpy(buf, &word, 4);
        }
    }
    else
    {
        uint32_t *words = (uint32_t *)(void *)buf;
        for (; len; len -= 4)
            *words++ = ESDHC_DATPORT;
    }
}

static int data_error(uint32_t status)
{
    return (status & IRQ_DATA_BAD) ? SDMMC_STATUS_INVALID_CRC
                                   : SDMMC_STATUS_TIMEOUT;
}

static int esdhc_read_data(const struct sdmmc_host_command *cmd)
{
    uint8_t *buf = cmd->buffer;
    struct patience p;
    uint32_t status;

    for (int block = 0; block < cmd->nr_blocks; block++)
    {
        patience_start(&p, LIMIT_DATA);
        while (!(ESDHC_PRSSTAT & PRS_READ_READY))
        {
            status = ESDHC_IRQSTAT;
            if ((status & IRQ_DATA_ERRORS) || !patience_wait(&p, true))
                return data_error(status);
        }

        read_fifo(buf, cmd->block_len);
        buf += cmd->block_len;

        if ((block & 7) == 7)
            yield();
    }

    /* the CRC of the last block is known only now */
    patience_start(&p, LIMIT_DATA);
    while (!((status = ESDHC_IRQSTAT) & (IRQ_DATA_DONE | IRQ_DATA_ERRORS)))
        if (!patience_wait(&p, true))
            return SDMMC_STATUS_TIMEOUT;

    return (status & IRQ_DATA_ERRORS) ? data_error(status) : SDMMC_STATUS_OK;
}

#ifdef HAVE_GUARDED_WRITES
static int esdhc_write_data(const struct sdmmc_host_command *cmd)
{
    const int piece = ways[esdhc.way].watermark * 4;
    const uint8_t *buf = cmd->buffer;
    struct patience p;
    uint32_t status;

    for (int at = 0; at < cmd->nr_blocks * SD_BLOCK_SIZE; at += piece)
    {
        write_block = at / SD_BLOCK_SIZE;

        /*
         * PRS_WRITE_READY means that there is room for a piece. It may still
         * be the one of the piece before: IRQ_WRITE_READY tells that there is
         * room again. Without it a millisecond is long enough to believe the
         * first one.
         */
        patience_start(&p, LIMIT_WRITE_BUSY);
        for (;;)
        {
            status = ESDHC_IRQSTAT;
            if (status & IRQ_DATA_ERRORS)
                return data_error(status);
            if ((ESDHC_PRSSTAT & PRS_WRITE_READY) &&
                ((status & IRQ_WRITE_READY) || p.waited > 1000))
                break;
            if (!patience_wait(&p, true))
                return data_error(status);
        }
        ESDHC_IRQSTAT = IRQ_WRITE_READY;

        for (int i = 0; i < piece; i += 4, buf += 4)
        {
            uint32_t word;
            memcpy(&word, buf, 4);
            ESDHC_DATPORT = word;
        }

        if ((at / SD_BLOCK_SIZE & 7) == 7)
            yield();
    }

    /* the answer to the last block, and the end of the time it takes */
    patience_start(&p, LIMIT_WRITE_BUSY);
    while (!((status = ESDHC_IRQSTAT) & (IRQ_DATA_DONE | IRQ_DATA_ERRORS)))
        if (!patience_wait(&p, true))
            return SDMMC_STATUS_TIMEOUT;
    if (status & IRQ_DATA_ERRORS)
        return data_error(status);

    /* That can come before the controller is really done (mx_sdhci.c), and an
     * error after it. If this takes too long the next command tells. */
    wait_present(PRS_DATA_INHIBIT | PRS_DATA_ACTIVE, 0, LIMIT_IDLE);
    status = ESDHC_IRQSTAT;

    /* DAT0 may stay low now if the card gets no clock any more. The CMD13s of
     * sdmmc_host_finish_write() give it one, and ask if it is done. */
    return (status & IRQ_DATA_ERRORS) ? data_error(status) : SDMMC_STATUS_OK;
}

bool sdmmc_host_write_settled(void)
{
    mutex_lock(&sd_host.lock);
    bool settled = sdmmc_host_can_restart() && esdhc.usable && !esdhc.abort &&
                   sd_ypr0n_inserted();
    mutex_unlock(&sd_host.lock);
    return settled;
}
#endif /* HAVE_GUARDED_WRITES */

static int esdhc_run_command(const struct sdmmc_host_command *cmd,
                             struct sdmmc_host_response *resp)
{
    const bool data = SDMMC_DATA_PRESENT(cmd->flags);
    uint32_t inhibit = PRS_CMD_INHIBIT;

    /* CMD12 is what ends a transfer which got stuck */
    if (cmd->command != SD_STOP_TRANSMISSION)
        inhibit |= PRS_DATA_INHIBIT;
    if (!wait_present(inhibit, 0, LIMIT_IDLE))
        return SDMMC_STATUS_ERROR;

    ESDHC_IRQSTAT = 0xffffffff;

    if (data)
    {
        /* PRS_READ_READY means that a whole block is there */
        ESDHC_WML = (cmd->block_len / 4) * 0x00010001;
#ifdef HAVE_GUARDED_WRITES
        if (SDMMC_DATA_DIR(cmd->flags) == SDMMC_DATA_WRITE)
            ESDHC_WML = ways[esdhc.way].watermark * 0x00010001;
        write_block = 0;
#endif
        ESDHC_SYSCTL = (ESDHC_SYSCTL & ~SYSCTL_TIMEOUT_MASK) | SYSCTL_TIMEOUT_MAX;
        /* 0xe000 as Samsung (c0154b20) */
        ESDHC_BLKATTR = (cmd->nr_blocks << 16) | 0xe000 | cmd->block_len;
    }

    if (!esdhc_issue(cmd))
        return SDMMC_STATUS_ERROR;

    struct patience p;
    uint32_t status;
    patience_start(&p, LIMIT_COMMAND);
    while (!((status = ESDHC_IRQSTAT) & (IRQ_CMD_DONE | IRQ_CMD_ERRORS)))
        if (!patience_wait(&p, true))
            return SDMMC_STATUS_TIMEOUT;

    /* a timeout also sets the CRC error when the two happen together */
    if (status & IRQ_CMD_TIMEOUT)
        return SDMMC_STATUS_TIMEOUT;
    if (status & IRQ_CMD_BAD)
        return SDMMC_STATUS_INVALID_CRC;

    struct sdmmc_host_response r = { { ESDHC_CMDRSP(0) } };
    if (SDMMC_RESP_LENGTH(cmd->flags) == SDMMC_RESP_LONG)
    {
        /* the controller leaves out the CRC byte: shift it back in */
        for (int i = 0; i < 4; i++)
        {
            r.data[i] = ESDHC_CMDRSP(3 - i) << 8;
            if (i < 3)
                r.data[i] |= ESDHC_CMDRSP(2 - i) >> 24;
        }
    }

    if (cmd->command == SD_APP_CMD)
        esdhc.app_command = (r.data[0] & SD_R1_APP_CMD) != 0;
    if (resp)
        *resp = r;

#ifdef HAVE_GUARDED_WRITES
    if (cmd->command == SD_SEND_STATUS)
        write_r1 = r.data[0];
    /* its state: "tran" and ready for data, or "data" */
    if (cmd->command == SD_SEND_STATUS &&
        ((r.data[0] >> 8 & 0x1f) == 9 || (r.data[0] >> 9 & 0xf) == 5))
        esdhc.storing = false;
#endif

#ifdef HAVE_GUARDED_WRITES
    if (data && SDMMC_DATA_DIR(cmd->flags) == SDMMC_DATA_WRITE)
        return esdhc_write_data(cmd);
#endif
    if (data)
        return esdhc_read_data(cmd);

#ifdef HAVE_GUARDED_WRITES
    /* The end of a write: seen on the player, the card's clock is off by now
     * (PRSSTAT fe8800f0) and DAT0 stays low. The CMD13s which follow ask. */
    if (cmd->command == SD_STOP_TRANSMISSION && pass.end)
        return SDMMC_STATUS_OK;
#endif

    if ((cmd->flags & SDMMC_RESP_BUSY) &&
        !wait_present(PRS_DAT0_HIGH, PRS_DAT0_HIGH, LIMIT_BUSY))
        return SDMMC_STATUS_TIMEOUT;

    return SDMMC_STATUS_OK;
}

static int esdhc_submit_command(void *controller,
                                const struct sdmmc_host_command *cmd,
                                struct sdmmc_host_response *resp)
{
    (void)controller;

    if (!esdhc.usable || esdhc.abort || !sd_ypr0n_inserted())
    {
        /* Somebody who tries again and again must not keep the storage thread
         * from hearing that the card is gone */
        sleep(1);
        return SDMMC_STATUS_ERROR;
    }

    if (SDMMC_DATA_PRESENT(cmd->flags) &&
        (cmd->nr_blocks == 0 || cmd->block_len == 0 ||
         cmd->block_len > SD_BLOCK_SIZE || (cmd->block_len & 3)))
        return SDMMC_STATUS_ERROR;

    /*
     * ACMD42 only disconnects the card's pull-up on DAT3 and Linux does not
     * use it. As CMD42 locks a card, number 42 is never sent: say it worked.
     */
    if (cmd->command == SD_SET_CLR_CARD_DETECT && esdhc.app_command &&
        !SDMMC_DATA_PRESENT(cmd->flags))
    {
        if (resp)
            memset(resp, 0, sizeof(*resp));
        return SDMMC_STATUS_OK;
    }

    unsigned int refused = esdhc.refused;
    int rc = esdhc_run_command(cmd, resp);

    if (rc && refused == esdhc.refused)
    {
        logf("sd: cmd%d failed %d", cmd->command, rc);
#ifdef HAVE_GUARDED_WRITES
        if (pass.end)
            note_trouble(cmd->command, rc);
#endif
        if (cmd->command != SD_SEND_IF_COND)    /* unknown to old cards */
            esdhc.errors++;
        esdhc.app_command = false;
        /* one after the other, as Samsung (c01552a0) */
        esdhc_reset(SYSCTL_RESET_CMD);
        esdhc_reset(SYSCTL_RESET_DATA);
    }

    return rc;
}

#ifdef HAVE_GUARDED_WRITES
/*
 * A card that is still storing something must not get a CMD0. Only after a
 * write: a read which broke off can keep DAT0 low too, and there CMD0 is the
 * cure. One which goes on for longer than the limit counts as gone: nobody
 * waits for it again, but it is used again if it gets ready after all.
 */
bool sdmmc_host_can_restart(void)
{
    static bool gave_up;
    /* The card needs a clock to let go of DAT0, and that only runs with a
     * command. This one it takes at any time. */
    const struct sdmmc_host_command cmd =
    {
        .command  = SD_SEND_STATUS,
        .argument = sd_host.cardinfo.rca,
        .flags    = SDMMC_RESP_SHORT,
    };

    for (long end = current_tick + LIMIT_STORING; ; )
    {
        if (!esdhc.usable || !esdhc.storing || !sd_ypr0n_inserted())
            break;
        if (!esdhc.abort)
            esdhc_submit_command(NULL, &cmd, NULL);
        if (!esdhc.storing || (ESDHC_PRSSTAT & PRS_DAT0_HIGH))
            break;
        if (gave_up || TIME_AFTER(current_tick, end))
        {
            gave_up = true;
            sleep(1);   /* let the others go on if somebody keeps trying */
            return false;
        }
        sleep(HZ/20);
    }

    gave_up = false;
    return true;
}
#endif /* HAVE_GUARDED_WRITES */

/** Rockbox **/

static const struct sdmmc_controller_ops esdhc_ops =
{
    .set_power_enabled  = esdhc_set_power_enabled,
    .set_bus_width      = esdhc_set_bus_width,
    .set_bus_clock      = esdhc_set_bus_clock,
    .submit_command     = esdhc_submit_command,
    .abort_command      = esdhc_abort_command,
};

/*
 * High speed is off until stage_sd() has shown on the player that the
 * board can do it: Samsung's system never drove the slot above 18 MHz.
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
    read_base_clock();

    /*
     * Samsung's kernel switches the card's clock off after each request, and
     * PLL3 with it if nobody else needs it (c0155324). PLLs are not ours to
     * start: use PLL2 then, which runs the memory. Only the selector and the
     * divider of eSDHC1 change, while its clock is off.
     */
    if (!esdhc.base_clock)
        set_base_clock(1, SDMMC_BUS_CLOCK_DEFAULT);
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
    if (same && sdguard_on())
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
