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
 * eSDHC1 of the i.MX37 below the common sdmmc_host layer: waiting, the
 * controller and its clock, and the commands. esdhc_issue() is the only place
 * which can send a command to the card, see sd-ypr0n.c for the rules.
 */

#include "esdhc-imx37-internal.h"

struct esdhc_state esdhc;

#ifdef HAVE_GUARDED_WRITES
/* Ways to write, the best one first. sdguard_start() takes the first which
 * works with this card. Nobody has seen the others being needed yet. */
const struct esdhc_way esdhc_ways[SD_WRITE_WAYS] =
{
    { SDMMC_BUS_CLOCK_DEFAULT, MAX_BLOCKS, 128 },
    { 12000000,                MAX_BLOCKS, 128 },
    { SDMMC_BUS_CLOCK_DEFAULT, 1,          128 },
    { 12000000,                1,          128 },
    { 12000000,                1,          16 },
};

/* The first thing that went wrong in each way */
struct esdhc_trouble esdhc_trouble[SD_WRITE_WAYS];
int esdhc_write_block;      /* how far the last write got */
uint32_t esdhc_write_r1;    /* the last answer to CMD13 */
#endif

/** Waiting **/


#ifdef YPR0N_SD_IRQ
struct semaphore esdhc_wakeup;

void esdhc_isr(void)
{
    ESDHC_IRQSIGEN = 0;
    semaphore_release(&esdhc_wakeup);
}

/* Until one of the bits is set in IRQSTAT, or a while. If it is already the
 * interrupt comes at once. */
static void sleep_until(uint32_t bits)
{
    semaphore_wait(&esdhc_wakeup, TIMEOUT_NOBLOCK);   /* one that came too late */
    ESDHC_IRQSIGEN = bits;
    semaphore_wait(&esdhc_wakeup, HZ/20);
    ESDHC_IRQSIGEN = 0;
}
#endif

void esdhc_patience_start(struct patience *p, unsigned int limit_us)
{
    p->waited = 0;
    p->limit = limit_us;
    p->end = current_tick + limit_us / (1000000 / HZ) + 2;
#ifdef YPR0N_SD_IRQ
    p->wake = 0;
#endif
}

bool esdhc_patience_wait(struct patience *p, bool may_yield)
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

bool esdhc_wait_present(uint32_t mask, uint32_t value, unsigned int limit_us)
{
    struct patience p;
    esdhc_patience_start(&p, limit_us);

    while ((ESDHC_PRSSTAT & mask) != value)
        if (!esdhc_patience_wait(&p, true))
            return false;

    return true;
}

/** Controller **/

bool esdhc_reset(uint32_t what)
{
    struct patience p = { .limit = LIMIT_RESET };
    bool aborted = esdhc.abort;

    esdhc.abort = false;    /* a reset after a removal has to finish too */
    BOX_SYSCTL_TO(s_ | what);
    ESDHC_SYSCTL |= what;

    bool ok = true;
    while (ok && (ESDHC_SYSCTL & what))
        ok = esdhc_patience_wait(&p, false);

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

void esdhc_read_base_clock(void)
{
    uint32_t div = CCM_CSCDR1;
    int sel = (CCM_CSCMR1 & CSCMR1_SEL_MASK) >> CSCMR1_SEL_SHIFT;

    esdhc.base_clock = source_rate(sel) /
        ((((div >> CSCDR1_PRED_SHIFT) & 7) + 1) *
         (((div >> CSCDR1_PODF_SHIFT) & 7) + 1));
}

/* Set eSDHC1's own divider to the fastest clock not above max */
void esdhc_set_base_clock(int sel, uint32_t max)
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
    esdhc_read_base_clock();
}

void esdhc_set_clock(uint32_t freq)
{
    if (!esdhc.usable)
        return;

#ifdef HAVE_GUARDED_WRITES
    /* More than 25 MHz is for reading only, and not on a card or slot that
     * needed a slower way to write */
    if (freq <= SDMMC_BUS_CLOCK_DEFAULT ||
        esdhc_ways[esdhc.way].max_clock < SDMMC_BUS_CLOCK_DEFAULT)
        freq = MIN(freq, esdhc_ways[esdhc.way].max_clock);
#endif

    /*
     * MBoot leaves 216 MHz / 12 = 18 MHz (CSCDR1 = 0x01450b21 at 0x700) and
     * Samsung's kernel does not change it, so that is the fastest the card
     * ran so far. Only high speed needs the divider changed.
     */
    if (freq > SDMMC_BUS_CLOCK_DEFAULT)
        esdhc_set_base_clock((CCM_CSCMR1 & CSCMR1_SEL_MASK) >> CSCMR1_SEL_SHIFT, freq);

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

    BOX_SYSCTL_TO((s_ & ~SYSCTL_CLOCK_MASK) | ((prescaler / 2) << 8) |
                  ((divider - 1) << 4));
    ESDHC_SYSCTL &= ~SYSCTL_CLOCK_MASK;
    ESDHC_SYSCTL |= ((prescaler / 2) << 8) | ((divider - 1) << 4);
    esdhc.bus_clock = esdhc.base_clock / prescaler / divider;
    udelay(10000);      /* as Samsung (c0155018) */
}

void esdhc_set_bus_clock(void *controller, uint32_t freq)
{
    (void)controller;
#ifdef YPR0N_SD_HIGH_SPEED
    esdhc.fast = esdhc.slow = false;    /* not before it was checked */
#endif
    esdhc_set_clock(freq);
}

void esdhc_set_bus_width(void *controller, uint32_t width)
{
    (void)controller;
    if (!esdhc.usable)
        return;

    ESDHC_PROCTL = (ESDHC_PROCTL & ~PROCTL_WIDTH_MASK) |
                   (width == SDMMC_BUS_WIDTH_4BIT ? PROCTL_WIDTH_4BIT : 0);
}

/* The supply stays on: only the controller starts over */
void esdhc_set_power_enabled(void *controller, bool enable)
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
    BOX_SYSCTL_TO(s_ | SYSCTL_INIT_CLOCKS);
    ESDHC_SYSCTL |= SYSCTL_INIT_CLOCKS;
    while ((ESDHC_SYSCTL & SYSCTL_INIT_CLOCKS) && esdhc_patience_wait(&p, false));
    udelay(1000);
}

void esdhc_abort_command(void *controller)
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
    return esdhc_ways[esdhc.way].blocks;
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
    if (esdhc_trouble[esdhc.way].failed)
        return;
    esdhc_trouble[esdhc.way].failed = true;
    esdhc_trouble[esdhc.way].command = command;
    esdhc_trouble[esdhc.way].rc = rc;
    esdhc_trouble[esdhc.way].block = esdhc_write_block;
    esdhc_trouble[esdhc.way].irqstat = ESDHC_IRQSTAT;
    esdhc_trouble[esdhc.way].prsstat = ESDHC_PRSSTAT;
    esdhc_trouble[esdhc.way].r1 = esdhc_write_r1;
}

bool sd_ypr0n_write_trouble(int way, char *buf, size_t len)
{
    if (!esdhc_trouble[way].failed)
        return false;
    snprintf(buf, len, "%d c%d e%d b%d %08lx %08lx %lx", way,
             esdhc_trouble[way].command, -esdhc_trouble[way].rc, esdhc_trouble[way].block,
             (unsigned long)esdhc_trouble[way].irqstat,
             (unsigned long)esdhc_trouble[way].prsstat,
             (unsigned long)esdhc_trouble[way].r1);
    return true;
}

/* CMD24 and CMD25, for sectors which there is a pass for */
static bool command_may_write(const struct sdmmc_host_command *cmd)
{
    uint32_t start = cmd->argument;

    if (!sdguard_on_nowait() || cmd->block_len != SD_BLOCK_SIZE ||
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
        esdhc_set_clock(slow ? SDMMC_BUS_CLOCK_DEFAULT : SDMMC_BUS_CLOCK_HS);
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
    if (!esdhc_wait_present(inhibit, 0, LIMIT_IDLE))
        return SDMMC_STATUS_ERROR;

    box_sd_step(SD_STEP_SETUP);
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
            ESDHC_WML = esdhc_ways[esdhc.way].watermark * 0x00010001;
        esdhc_write_block = 0;
#endif
        ESDHC_SYSCTL = (ESDHC_SYSCTL & ~SYSCTL_TIMEOUT_MASK) | SYSCTL_TIMEOUT_MAX;
        /* 0xe000 as Samsung (c0154b20) */
        ESDHC_BLKATTR = (cmd->nr_blocks << 16) | 0xe000 | cmd->block_len;
    }

#ifdef YPR0N_SD_DMA
    /* Until dma_read() the SDMA does not look at its descriptors. If the
     * command fails the reset after it puts IRQSTATEN right. */
    const int pieces = data && esdhc_dma_can_read(cmd) ? esdhc_dma_prepare(cmd) : 0;
#endif

    box_sd_step(SD_STEP_SEND);
    if (!esdhc_issue(cmd))
    {
        ESDHC_IRQSTATEN = IRQ_WATCHED;
        return SDMMC_STATUS_ERROR;
    }

    struct patience p;
    uint32_t status;
    box_sd_step(SD_STEP_ANSWER);
    BOX_TEST_HANG(5);
    esdhc_patience_start(&p, LIMIT_COMMAND);
    while (!((status = ESDHC_IRQSTAT) & (IRQ_CMD_DONE | IRQ_CMD_ERRORS)))
        if (!esdhc_patience_wait(&p, true))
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
        esdhc_write_r1 = r.data[0];
    /* its state: "tran" and ready for data, or "data" */
    if (cmd->command == SD_SEND_STATUS &&
        ((r.data[0] >> 8 & 0x1f) == 9 || (r.data[0] >> 9 & 0xf) == 5))
        esdhc.storing = false;
#endif

    box_sd_step(data ? SD_STEP_DATA : SD_STEP_BUSY);
#ifdef HAVE_GUARDED_WRITES
    if (data && SDMMC_DATA_DIR(cmd->flags) == SDMMC_DATA_WRITE)
        return esdhc_write_data(cmd);
#endif
#ifdef YPR0N_SD_DMA
    if (pieces)
        return esdhc_dma_read(cmd, pieces);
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
        !esdhc_wait_present(PRS_DAT0_HIGH, PRS_DAT0_HIGH, LIMIT_BUSY))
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

int esdhc_submit_command(void *controller,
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
    box_sd(cmd->command, SDMMC_DATA_PRESENT(cmd->flags) ? cmd->nr_blocks : 0,
           SDMMC_DATA_DIR(cmd->flags) == SDMMC_DATA_WRITE, cmd->argument);
    int rc = esdhc_run_command(cmd, resp);
    box_sd_end(rc);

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
            esdhc_set_clock(SDMMC_BUS_CLOCK_IDENT);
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
