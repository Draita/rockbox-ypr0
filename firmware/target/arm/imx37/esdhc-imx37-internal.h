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

/* Inside esdhc-imx37*.c and sd-ypr0n.c only: what the parts of the driver of
 * the eSDHC1 controller share. */

#ifndef ESDHC_IMX37_INTERNAL_H
#define ESDHC_IMX37_INTERNAL_H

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
#include "blackbox-ypr0n.h"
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

/* For the black box, before a write to it: it can hang the bus */
#ifdef YPR0N_BOX
#define BOX_SYSCTL_TO(value) \
    do { uint32_t s_ = ESDHC_SYSCTL; box_event(BOX_SYSCTL, s_, value); } while (0)
#else
#define BOX_SYSCTL_TO(value)    do { } while (0)
#endif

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

struct esdhc_state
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
};

extern struct sdmmc_host sd_host;
extern struct esdhc_state esdhc;

#ifdef HAVE_GUARDED_WRITES
/* Ways to write, the best one first. sdguard_start() takes the first which
 * works with this card. Nobody has seen the others being needed yet. */
struct esdhc_way
{
    uint32_t max_clock;
    uint16_t blocks;        /* with one command */
    uint8_t watermark;      /* words that fit when the controller asks */
};
struct esdhc_trouble
{
    bool failed;
    uint8_t command;
    int8_t rc;
    uint16_t block;
    uint32_t irqstat, prsstat, r1;
};
extern const struct esdhc_way esdhc_ways[SD_WRITE_WAYS];
extern struct esdhc_trouble esdhc_trouble[SD_WRITE_WAYS];
extern int esdhc_write_block;   /* how far the last write got */
extern uint32_t esdhc_write_r1; /* the last answer to CMD13 */
#endif

/* esdhc-imx37.c: waiting, the controller, the commands */
#ifdef YPR0N_SD_IRQ
extern struct semaphore esdhc_wakeup;
void esdhc_isr(void);
#endif
void esdhc_patience_start(struct patience *p, unsigned int limit_us);
bool esdhc_patience_wait(struct patience *p, bool may_yield);
bool esdhc_wait_present(uint32_t mask, uint32_t value, unsigned int limit_us);
bool esdhc_reset(uint32_t what);
void esdhc_read_base_clock(void);
void esdhc_set_base_clock(int sel, uint32_t max);
void esdhc_set_clock(uint32_t freq);
void esdhc_set_bus_clock(void *controller, uint32_t freq);
void esdhc_set_bus_width(void *controller, uint32_t width);
void esdhc_set_power_enabled(void *controller, bool enable);
void esdhc_abort_command(void *controller);
int esdhc_submit_command(void *controller, const struct sdmmc_host_command *cmd,
                         struct sdmmc_host_response *resp);

/* esdhc-data-imx37.c: moving the data */
int esdhc_read_data(const struct sdmmc_host_command *cmd);
#ifdef HAVE_GUARDED_WRITES
int esdhc_write_data(const struct sdmmc_host_command *cmd);
#endif
#ifdef YPR0N_SD_DMA
void esdhc_dma_init(void);
bool esdhc_dma_can_read(const struct sdmmc_host_command *cmd);
int esdhc_dma_prepare(const struct sdmmc_host_command *cmd);
void esdhc_dma_stop(bool for_ever);
int esdhc_dma_read(const struct sdmmc_host_command *cmd, int pieces);
#endif

#endif /* ESDHC_IMX37_INTERNAL_H */
