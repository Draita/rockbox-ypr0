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
 * eSDHC1 of the i.MX37, moving the data: by the CPU, or by the SDMA when it is
 * built with YPR0N_SD_DMA.
 */

#include "esdhc-imx37-internal.h"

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

void esdhc_dma_init(void)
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

bool esdhc_dma_can_read(const struct sdmmc_host_command *cmd)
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
int esdhc_dma_prepare(const struct sdmmc_host_command *cmd)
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
void esdhc_dma_stop(bool for_ever)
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
int esdhc_dma_read(const struct sdmmc_host_command *cmd, int pieces)
{
    struct patience p;
    uint32_t status;
    int rc = SDMMC_STATUS_OK;

    esdhc_patience_start(&p, LIMIT_DMA);
    p.waited = PATIENCE;
    p.wake = IRQ_DATA_DONE | IRQ_DATA_ERRORS;
    sdma_channel_run(DMA_CHANNEL);

    while (!((status = ESDHC_IRQSTAT) & (IRQ_DATA_DONE | IRQ_DATA_ERRORS)))
        if (!esdhc_patience_wait(&p, true))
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
        esdhc_dma_stop(rc == SDMMC_STATUS_ERROR ||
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

/*
 * PRS_READ_READY can still be the one of the block before, so soon after its
 * last word. A read of an empty port gives wrong data, or may never end; Linux
 * waits 0.1 ms before each block on Freescale's controllers for a reason it
 * doesn't tell (SDHCI_QUIRK_PIO_NEEDS_DELAY, drivers/mmc/host/sdhci-esdhc.h).
 * So a block needs a new IRQ_READ_READY too. That is cleared before the words
 * are read, as sdhci_irq() does (drivers/mmc/host/sdhci.c): the next block only
 * gets there when they are out, so it can't be missed.
 *
 * It is not known if the bit is set once for each block, or for as long as there
 * is one. Then it is back at once. Returns true in that case.
 */
static bool clear_read_ready(void)
{
    ESDHC_IRQSTAT = IRQ_READ_READY;
    (void)ESDHC_PRSSTAT;
    return ESDHC_IRQSTAT & IRQ_READ_READY;
}

/* For a bit that follows: until it can be cleared, so this block is gone. The
 * next one takes 20 us or more. If that came during an interrupt the bit stays,
 * and is right. */
static void wait_read_ready_gone(void)
{
    unsigned long start = usec_timer();

    /* The count is for the case that the timer stands still */
    for (int i = 0; i < 1000 && clear_read_ready() &&
                    usec_timer() - start < 10; i++);
}

int esdhc_read_data(const struct sdmmc_host_command *cmd)
{
    uint8_t *buf = cmd->buffer;
    const unsigned int limit = esdhc.bad_tries ? LIMIT_DATA : LIMIT_DATA_FIRST;
    struct patience p;
    uint32_t status;

    for (int block = 0; block < cmd->nr_blocks; block++)
    {
        esdhc_patience_start(&p, limit);
#ifdef YPR0N_SD_IRQ
        /* the first takes a tenth of a millisecond or more, the others less */
        p.wake = IRQ_READ_READY | IRQ_DATA_ERRORS;
        if (block == 0)
            p.waited = PATIENCE;
#endif
        for (;;)
        {
            status = ESDHC_IRQSTAT;
            if (status & IRQ_DATA_ERRORS)
                return data_error(status);
            if ((status & IRQ_READ_READY) &&
                (ESDHC_PRSSTAT & PRS_READ_READY))
                break;
            if (!esdhc_patience_wait(&p, true))
                return data_error(status);
        }
        bool follows = clear_read_ready();

        read_fifo(buf, cmd->block_len);
        if (follows && block < cmd->nr_blocks - 1)
            wait_read_ready_gone();
        buf += cmd->block_len;

        if ((block & 7) == 7)
            yield();
    }

    /* the CRC of the last block is known only now */
    esdhc_patience_start(&p, limit);
    while (!((status = ESDHC_IRQSTAT) & (IRQ_DATA_DONE | IRQ_DATA_ERRORS)))
        if (!esdhc_patience_wait(&p, true))
            return SDMMC_STATUS_TIMEOUT;

    return (status & IRQ_DATA_ERRORS) ? data_error(status) : SDMMC_STATUS_OK;
}

#ifdef HAVE_GUARDED_WRITES
int esdhc_write_data(const struct sdmmc_host_command *cmd)
{
    const int piece = esdhc_ways[esdhc.way].watermark * 4;
    const uint8_t *buf = cmd->buffer;
    struct patience p;
    uint32_t status;

    for (int at = 0; at < cmd->nr_blocks * SD_BLOCK_SIZE; at += piece)
    {
        esdhc_write_block = at / SD_BLOCK_SIZE;

        /*
         * PRS_WRITE_READY means that there is room for a piece. It may still
         * be the one of the piece before: IRQ_WRITE_READY tells that there is
         * room again. It comes for the first piece as well: the first bit is
         * 0 when idle. No guess without it: what is written to a full FIFO is
         * lost, and the card may get wrong data with a good CRC.
         */
        esdhc_patience_start(&p, LIMIT_WRITE_BUSY);
        for (;;)
        {
            status = ESDHC_IRQSTAT;
            if (status & IRQ_DATA_ERRORS)
                return data_error(status);
            if ((ESDHC_PRSSTAT & PRS_WRITE_READY) &&
                (status & IRQ_WRITE_READY))
                break;
            if (!esdhc_patience_wait(&p, true))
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

#if defined(YPR0N_USB) && !defined(BOOTLOADER)
    sdmmc_last_word_us = usec_timer();  /* for the USB log line */
#endif
    /* the answer to the last block, and the end of the time it takes */
    esdhc_patience_start(&p, LIMIT_WRITE_BUSY);
    while (!((status = ESDHC_IRQSTAT) & (IRQ_DATA_DONE | IRQ_DATA_ERRORS)))
        if (!esdhc_patience_wait(&p, true))
            return SDMMC_STATUS_TIMEOUT;
    if (status & IRQ_DATA_ERRORS)
        return data_error(status);

    /* That can come before the controller is really done (mx_sdhci.c), and an
     * error after it. If this takes too long the next command tells. */
    esdhc_wait_present(PRS_DATA_INHIBIT | PRS_DATA_ACTIVE, 0, LIMIT_IDLE);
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
