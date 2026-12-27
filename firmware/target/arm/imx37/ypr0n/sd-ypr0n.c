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
#define IRQ_READ_READY      0x00000020
#define IRQ_CMD_TIMEOUT     0x00010000
#define IRQ_CMD_BAD         0x000e0000  /* CRC, end bit, index */
#define IRQ_CMD_ERRORS      (IRQ_CMD_TIMEOUT | IRQ_CMD_BAD)
#define IRQ_DATA_TIMEOUT    0x00100000
#define IRQ_DATA_BAD        0x00600000  /* CRC, end bit */
#define IRQ_DATA_ERRORS     (IRQ_DATA_TIMEOUT | IRQ_DATA_BAD)
/* As Samsung's kernel (c015463c) */
#define IRQ_WATCHED         0x107f003b
/* Ready for reading, for writing, and the controller's own DMA. Off while the
 * SDMA works, as Samsung's kernel (0x38 at c0155388). */
#define IRQ_FIFO            0x00000038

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
#define LIMIT_DATA_FIRST    200000  /* until it is tried again */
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
    uint32_t bad_argument;  /* of the last transfer that failed, */
    unsigned int bad_tries; /* how often, 0: it went well after all */
#ifdef YPR0N_SD_HIGH_SPEED
    bool fast;              /* the card is in high speed mode */
    bool slow;              /* but goes slower, it was written to */
    long slow_until;
#endif
#ifdef YPR0N_SD_DMA
    bool dma;               /* the SDMA works */
#endif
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
#ifdef YPR0N_SD_IRQ
    uint32_t wake;          /* bits of IRQSTAT that end the wait, or 0 */
#endif
};

#ifdef YPR0N_SD_IRQ
static struct semaphore wakeup;

static void esdhc_isr(void)
{
    ESDHC_IRQSIGEN = 0;
    semaphore_release(&wakeup);
}

/* Until one of the bits is set in IRQSTAT, or a while. If it is already the
 * interrupt comes at once. */
static void sleep_until(uint32_t bits)
{
    semaphore_wait(&wakeup, TIMEOUT_NOBLOCK);   /* one that came too late */
    ESDHC_IRQSIGEN = bits;
    semaphore_wait(&wakeup, HZ/20);
    ESDHC_IRQSIGEN = 0;
}
#endif

static void patience_start(struct patience *p, unsigned int limit_us)
{
    p->waited = 0;
    p->limit = limit_us;
    p->end = current_tick + limit_us / (1000000 / HZ) + 2;
#ifdef YPR0N_SD_IRQ
    p->wake = 0;
#endif
}

static bool patience_wait(struct patience *p, bool may_yield)
{
    if (p->waited >= p->limit || esdhc.abort)
        return false;

    if (p->waited++ >= PATIENCE && may_yield)
    {
        if (!sd_ypr0n_inserted() || TIME_AFTER(current_tick, p->end))
            return false;
#ifdef YPR0N_SD_IRQ
        if (p->wake && irq_enabled())
        {
            sleep_until(p->wake);
            return !esdhc.abort;
        }
#endif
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

static void set_clock(uint32_t freq)
{
    if (!esdhc.usable)
        return;

#ifdef HAVE_GUARDED_WRITES
    /* More than 25 MHz is for reading only, and not on a card or slot that
     * needed a slower way to write */
    if (freq <= SDMMC_BUS_CLOCK_DEFAULT ||
        ways[esdhc.way].max_clock < SDMMC_BUS_CLOCK_DEFAULT)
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

static void esdhc_set_bus_clock(void *controller, uint32_t freq)
{
    (void)controller;
#ifdef YPR0N_SD_HIGH_SPEED
    esdhc.fast = esdhc.slow = false;    /* not before it was checked */
#endif
    set_clock(freq);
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

#ifdef YPR0N_SD_DMA
/*
 * Reading with the SDMA, with the values of Samsung's kernel: 512 bytes for
 * each request (table at c022df4c), 128 words in WML (c0156538), no more than
 * 32 kB in a descriptor (c0156074), the script of the ROM.
 *
 * Only whole cache lines which belong to the buffer are given to it. In one
 * that does not start on a line everything but the last block is put up to 31
 * bytes too far, and moved back. The last block then goes by way of dma_last.
 */
#define DMA_CHANNEL         30
#define DMA_MIN_BLOCKS      8       /* less is faster without */
#define DMA_PIECE           (64 * SD_BLOCK_SIZE)
#define DMA_PIECES          (MAX_BLOCKS / 64 + 1)
#define LIMIT_DMA           2000000 /* for a whole command */
#define LIMIT_DMA_LAST      1000    /* what it still does after the card */

static struct buffer_descriptor_extd dma_bd[DMA_PIECES] NOCACHEBSS_ATTR;
static uint8_t dma_last[SD_BLOCK_SIZE] NOCACHEBSS_ATTR
    __attribute__((aligned(CACHEALIGN_SIZE)));
static struct channel_descriptor dma_cd =
{
    .bd_count  = 0,         /* dma_stop() ends them, these are longer */
    .shp_addr  = SDHC1_BASE_ADDR + 0x20,
    .wml       = SD_BLOCK_SIZE,
    .per_type  = SDMA_PER_SDHC,
    .tran_type = SDMA_TRAN_PER_2_EMI,
    .event_id1 = SDMA_REQ_SDHC1,
};

/* mxc_board_init() of the BSP: spba_take_ownership(SPBA_SDHC1, A | C) */
#define SPBA_SDHC1          REG32(SPBA_CTRL_BASE_ADDR + 0x04)
#define SPBA_CPU_AND_SDMA   5

static void dma_init(void)
{
    if ((SPBA_SDHC1 & 7) != SPBA_CPU_AND_SDMA)
        SPBA_SDHC1 = SPBA_CPU_AND_SDMA;

    esdhc.dma = (SPBA_SDHC1 & 7) == SPBA_CPU_AND_SDMA && sdma_init() &&
                sdma_channel_init(DMA_CHANNEL, &dma_cd, &dma_bd[0].bd);
}

/* The variables, or all that is above the image: never code, the stack of the
 * start, the frames or the page tables */
static bool dma_may_write(uint32_t addr, uint32_t size)
{
    extern char _edata[], _end[];

    return (addr >= (uint32_t)_edata && addr < (uint32_t)_end &&
            size <= (uint32_t)_end - addr) ||
           (addr >= RESERVED_END && addr < UNCACHED_TOP &&
            size <= UNCACHED_TOP - addr);
}

static bool dma_can_read(const struct sdmmc_host_command *cmd)
{

    return esdhc.dma && SDMMC_DATA_DIR(cmd->flags) == SDMMC_DATA_READ &&
           cmd->nr_blocks >= DMA_MIN_BLOCKS && cmd->nr_blocks <= MAX_BLOCKS &&
           cmd->block_len == SD_BLOCK_SIZE && irq_enabled() &&
           dma_may_write((uint32_t)cmd->buffer, cmd->nr_blocks * SD_BLOCK_SIZE);
}

static void dma_piece(int i, uint32_t addr, uint32_t len, bool last)
{
    dma_bd[i].bd.buf_addr = addr;
    dma_bd[i].buf_addr_ext = 0;
    dma_bd[i].bd.mode = (struct mode_count)
        { .count = len, .command = TRANSFER_32BIT,
          .status = BD_DONE | BD_EXTD | (last ? BD_WRAP : BD_CONT) };
}

/* Before the command. Returns the number of descriptors. */
static int dma_prepare(const struct sdmmc_host_command *cmd)
{
    uint32_t addr = CACHEALIGN_UP((uint32_t)cmd->buffer);
    uint32_t left = cmd->nr_blocks * SD_BLOCK_SIZE;
    const bool moved = addr != (uint32_t)cmd->buffer;
    int n = 0;

    if (moved)
        left -= SD_BLOCK_SIZE;
    /* the lines are ours alone, nothing in them is worth keeping */
    discard_dcache_range((void *)addr, left);

    while (left)
    {
        uint32_t len = MIN(left, DMA_PIECE);
        left -= len;
        dma_piece(n++, addr, len, !left && !moved);
        addr += len;
    }
    if (moved)
        dma_piece(n++, addr_virt_to_phys((uintptr_t)dma_last), SD_BLOCK_SIZE,
                  true);

    /* out of the write buffer before the SDMA is started */
    asm volatile ("mcr p15, 0, %0, c7, c10, 4" : : "r"(0));
    ESDHC_IRQSTATEN = IRQ_WATCHED & ~IRQ_FIFO;
    return n;
}

/* After this it writes nowhere any more. A script that runs isn't stopped, it
 * ends its 512 bytes first; a millisecond is Freescale's own advice. */
static void dma_stop(bool for_ever)
{
    ESDHC_IRQSTATEN = IRQ_WATCHED;      /* no more requests */
    for (int i = 0; i < DMA_PIECES; i++)
        dma_bd[i].bd.mode.status &= ~BD_DONE;
    if (!sdma_channel_stop(DMA_CHANNEL))
        for_ever = true;
    udelay(1000);

    if (!for_ever && sdma_channel_reset(DMA_CHANNEL))
        return;
    sdma_channel_close(DMA_CHANNEL);
    esdhc.dma = false;
    ramlog_puts("sd: no DMA any more");
}

/* The command was accepted */
static int dma_read(const struct sdmmc_host_command *cmd, int pieces)
{
    struct patience p;
    uint32_t status;
    int rc = SDMMC_STATUS_OK;

    patience_start(&p, LIMIT_DMA);
    p.waited = PATIENCE;
    p.wake = IRQ_DATA_DONE | IRQ_DATA_ERRORS;
    sdma_channel_run(DMA_CHANNEL);

    while (!((status = ESDHC_IRQSTAT) & (IRQ_DATA_DONE | IRQ_DATA_ERRORS)))
        if (!patience_wait(&p, true))
        {
            rc = SDMMC_STATUS_TIMEOUT;
            break;
        }
    if (status & IRQ_DATA_ERRORS)
        rc = data_error(status);

    /* The card is done, and what it sent was right. Is it all in RAM? */
    for (int i = 0, us = 0; i < pieces && !rc; )
    {
        if (!(dma_bd[i].bd.mode.status & (BD_DONE | BD_RROR)))
            i++;
        else if ((dma_bd[i].bd.mode.status & BD_RROR) || us++ >= LIMIT_DMA_LAST)
            rc = SDMMC_STATUS_ERROR;
        else
            udelay(1);
    }

    if (rc)
    {
        /* Data that nobody takes is not the card's fault */
        dma_stop(rc == SDMMC_STATUS_ERROR ||
                 (rc == SDMMC_STATUS_TIMEOUT && sd_ypr0n_inserted() &&
                  (ESDHC_PRSSTAT & PRS_READ_READY)));
        return rc;
    }
    ESDHC_IRQSTATEN = IRQ_WATCHED;

    uint8_t *buf = cmd->buffer, *at = (void *)CACHEALIGN_UP((uintptr_t)buf);
    size_t size = cmd->nr_blocks * SD_BLOCK_SIZE;
    if (at == buf)
        discard_dcache_range(at, size);
    else
    {
        size -= SD_BLOCK_SIZE;
        discard_dcache_range(at, size);
        memmove(buf, at, size);
        memcpy(buf + size, dma_last, SD_BLOCK_SIZE);
    }
    return SDMMC_STATUS_OK;
}
#endif /* YPR0N_SD_DMA */

static int esdhc_read_data(const struct sdmmc_host_command *cmd)
{
    uint8_t *buf = cmd->buffer;
    const unsigned int limit = esdhc.bad_tries ? LIMIT_DATA : LIMIT_DATA_FIRST;
    struct patience p;
    uint32_t status;

    for (int block = 0; block < cmd->nr_blocks; block++)
    {
        patience_start(&p, limit);
#ifdef YPR0N_SD_IRQ
        /* the first takes a tenth of a millisecond or more, the others less */
        p.wake = IRQ_READ_READY | IRQ_DATA_ERRORS;
        if (block == 0)
            p.waited = PATIENCE;
        else
            ESDHC_IRQSTAT = IRQ_READ_READY;     /* of the block before */
#endif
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
    patience_start(&p, limit);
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
         * room again. It comes for the first piece as well: the first bit is
         * 0 when idle. No guess without it: what is written to a full FIFO is
         * lost, and the card may get wrong data with a good CRC.
         */
        patience_start(&p, LIMIT_WRITE_BUSY);
        for (;;)
        {
            status = ESDHC_IRQSTAT;
            if (status & IRQ_DATA_ERRORS)
                return data_error(status);
            if ((ESDHC_PRSSTAT & PRS_WRITE_READY) &&
                (status & IRQ_WRITE_READY))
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

#ifdef YPR0N_SD_HIGH_SPEED
/*
 * Before a command with data, when the card is idle. Writes go at the speed
 * they were tried at, and what is read soon after them too: that is mostly to
 * see if they are right. Samsung's kernel does it like this always: the card in
 * high speed mode, the clock at 18 MHz.
 */
static void choose_clock(bool write)
{
    if (!esdhc.fast)
        return;
    if (write)
        esdhc.slow_until = current_tick + 2*HZ;

    bool slow = write || (esdhc.slow &&
                          TIME_BEFORE(current_tick, esdhc.slow_until));
    if (slow != esdhc.slow)
    {
        esdhc.slow = slow;
        set_clock(slow ? SDMMC_BUS_CLOCK_DEFAULT : SDMMC_BUS_CLOCK_HS);
    }
}
#endif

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

#ifdef YPR0N_SD_HIGH_SPEED
    if (data)
        choose_clock(SDMMC_DATA_DIR(cmd->flags) == SDMMC_DATA_WRITE);
#endif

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

#ifdef YPR0N_SD_DMA
    /* Until dma_read() the SDMA does not look at its descriptors. If the
     * command fails the reset after it puts IRQSTATEN right. */
    const int pieces = data && dma_can_read(cmd) ? dma_prepare(cmd) : 0;
#endif

    if (!esdhc_issue(cmd))
    {
        ESDHC_IRQSTATEN = IRQ_WATCHED;
        return SDMMC_STATUS_ERROR;
    }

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
#ifdef YPR0N_SD_DMA
    if (pieces)
        return dma_read(cmd, pieces);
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

/*
 * What goes wrong is in the RAM log: a stall is over after a retry and nobody
 * else tells. Here under the host's lock, so the text needs no stack. Only the
 * first ones, then their number, or they would push out all else.
 */
#define ERROR_LINES     60
#define ERROR_COUNTS    50

static void log_error(const struct sdmmc_host_command *cmd, int rc,
                      unsigned long us)
{
    static char text[100];

    if (esdhc.errors > ERROR_LINES)
    {
        if (esdhc.errors % ERROR_COUNTS)
            return;
        snprintf(text, sizeof(text), "sd: %u errors", esdhc.errors);
    }
    else
        snprintf(text, sizeof(text), "sd: cmd%d %lx n%d error %d, %lx %lx, "
                 "%lu ms, tick %ld", cmd->command,
                 (unsigned long)cmd->argument,
                 SDMMC_DATA_PRESENT(cmd->flags) ? cmd->nr_blocks : 0, rc,
                 (unsigned long)ESDHC_IRQSTAT, (unsigned long)ESDHC_PRSSTAT,
                 us / 1000, current_tick);
    ramlog_puts(text);
}

/* Is a transfer that failed done again, and how does that end? */
static void note_transfer(const struct sdmmc_host_command *cmd, int rc)
{
    static char text[60];

    if (rc)
    {
        if (cmd->argument != esdhc.bad_argument)
            esdhc.bad_tries = 0;
        esdhc.bad_argument = cmd->argument;
        esdhc.bad_tries++;
    }
    else if (esdhc.bad_tries && cmd->argument == esdhc.bad_argument)
    {
        if (esdhc.errors <= ERROR_LINES)
        {
            snprintf(text, sizeof(text), "sd: %lx good after %u",
                     (unsigned long)cmd->argument, esdhc.bad_tries);
            ramlog_puts(text);
        }
        esdhc.bad_tries = 0;
    }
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
    unsigned long start = usec_timer();
    int rc = esdhc_run_command(cmd, resp);

    if (SDMMC_DATA_PRESENT(cmd->flags) && refused == esdhc.refused)
        note_transfer(cmd, rc);
    if (rc && refused == esdhc.refused)
    {
        logf("sd: cmd%d failed %d", cmd->command, rc);
#ifdef HAVE_GUARDED_WRITES
        if (pass.end)
            note_trouble(cmd->command, rc);
#endif
        if (cmd->command != SD_SEND_IF_COND)    /* unknown to old cards */
        {
            esdhc.errors++;
            log_error(cmd, rc, usec_timer() - start);
        }
        esdhc.app_command = false;
#ifdef YPR0N_SD_HIGH_SPEED
        /* Whatever it was, it does not happen at this speed twice. The layer
         * above starts the card over, slower, and tries again. */
        if (esdhc.bus_clock > SDMMC_BUS_CLOCK_DEFAULT &&
            (rc == SDMMC_STATUS_TIMEOUT || rc == SDMMC_STATUS_INVALID_CRC) &&
            sd_ypr0n_inserted())
        {
            sd_host.config.bus_clock_hs = 0;
            ramlog_printf("sd: no high speed any more, cmd%d %d", cmd->command,
                          rc);
        }
#endif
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
        else
        {
            /* It was out, and the controller was reset then: there is no clock
             * and no command. 80 clocks harm no card, whatever it is doing. */
            set_clock(SDMMC_BUS_CLOCK_IDENT);
            esdhc_set_power_enabled(NULL, true);
        }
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
        set_clock(SDMMC_BUS_CLOCK_DEFAULT);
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
        dma_stop(true);
    }
    else if (!rc && dma && !check_read(1))
    {
        rc = SDMMC_STATUS_ERROR;
        if (sd_ypr0n_inserted() && esdhc.dma)
        {
            ramlog_puts("sd: wrong data by DMA");
            dma_stop(true);
        }
    }
#endif
#ifdef YPR0N_SD_HIGH_SPEED
    if (!rc && fast)
    {
        set_clock(SDMMC_BUS_CLOCK_HS);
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
#ifdef YPR0N_SD_IRQ
    semaphore_init(&wakeup, 1, 0);
    if (esdhc.usable)
        tzic_enable_int(INT_SDHC1, INT_PRIO_DEFAULT, esdhc_isr);
#endif
#ifdef YPR0N_SD_DMA
    if (esdhc.usable)
        dma_init();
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
