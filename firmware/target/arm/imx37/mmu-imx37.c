/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 by the Rockbox contributors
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
#include "config.h"
#include "system.h"
#include "imx37.h"
#include "mmu-imx37.h"

/* First level entries (ARMv6 format). Domain 0. */
#define SECTION         0x00000002
#define TABLE           0x00000001
#define S_BUFFER        (1 << 2)
#define S_CACHE         (1 << 3)
#define S_XN            (1 << 4)
#define S_RW            (1 << 10)               /* privileged only */
#define S_RO            (1 << 15 | 1 << 10)
#define S_TEX(n)        ((n) << 12)

#define S_CACHED        (S_CACHE | S_BUFFER)    /* write back, L1 and L2 */
#define S_UNCACHED      S_TEX(1)                /* normal memory */
#define S_STRICT        0                       /* strongly ordered */
#define S_DEVICE        (S_TEX(2) | S_XN)       /* non-shared, as BSP mm.c */

/* Second level: 4 kB pages */
#define P_XN            (1 << 0)
#define P_SMALL         (1 << 1)
#define P_RW            (1 << 4)
#define P_RO            (1 << 9 | 1 << 4)
#define P_DEVICE        (2 << 6 | P_XN)         /* non-shared: TEX 2, C 0, B 0 */
#define P_SHARED_DEVICE (1 << 2 | P_XN)         /* shared: TEX 0, C 0, B 1 */

#define MB              0x100000

/* What is not in these lists can't be reached: an access stops with an error
 * on the screen instead of doing damage. So only what this program uses is in
 * them, and never the flash controller (0x7fff0000 and 0xe3fdb000). The PLLs
 * and the memory controller can only be read. */
static const struct section
{
    uint32_t va, pa;
    uint16_t count;
    uint16_t flags;     /* never more than 16 bits, see above */
} sections[] =
{
#ifdef YPR0N_MENU
    /* Only its own 8 MB, the RAM log and, to look at, the first megabyte with
     * the hand-over data. What Linux needs can't be changed by accident. */
    { 0x00000000,       VECTORS_BASE,       1, S_CACHED | S_RO },
    { DRAM_BASE,        DRAM_BASE,          1, S_STRICT | S_XN | S_RO },
    { DRAM_BASE + NOCACHE_BASE + 0x400000, DRAM_BASE + 0x400000,
                                            1, S_STRICT | S_XN | S_RW },
    { IMAGE_BASE,       IMAGE_BASE,
      (UNCACHED_TOP - IMAGE_BASE) / MB,        S_CACHED | S_RW },
    { UNCACHED_TOP,     UNCACHED_TOP,       1, S_UNCACHED | S_XN | S_RW },
    { IMAGE_BASE + NOCACHE_BASE, IMAGE_BASE,
      (UNCACHED_TOP - IMAGE_BASE) / MB,        S_STRICT | S_XN | S_RW },
#else
    /* The vectors. Read only, so that writing through NULL is noticed. */
    { 0x00000000,       DRAM_BASE,          1, S_CACHED | S_RO },
    { DRAM_BASE,        DRAM_BASE,
      (UNCACHED_TOP - DRAM_BASE) / MB,         S_CACHED | S_RW },
    { UNCACHED_TOP,     UNCACHED_TOP,       1, S_UNCACHED | S_XN | S_RW },
    /* For descriptors and buffers shared with DMA: writes arrive in order */
    { DRAM_BASE + NOCACHE_BASE, DRAM_BASE,
      (UNCACHED_TOP - DRAM_BASE) / MB,         S_STRICT | S_XN | S_RW },
    { IPU_REG_BASE_ADDR, IPU_REG_BASE_ADDR, 1, S_DEVICE | S_RW },
    { IPU_REG_BASE_ADDR + 0x1000000,
      IPU_REG_BASE_ADDR + 0x1000000,        1, S_DEVICE | S_RW },
#endif
    { L2CC_BASE_ADDR,   L2CC_BASE_ADDR,     1, S_DEVICE | S_RW },
    { PLATFORM_BASE_ADDR, PLATFORM_BASE_ADDR, 1, S_DEVICE | S_RW },
    { TZIC_BASE_ADDR,   TZIC_BASE_ADDR,     1, S_DEVICE | S_RW },
    { SPBA0_BASE_ADDR,  SPBA0_BASE_ADDR,    1, S_DEVICE | S_RW },
};

/* Blocks of 16 kB, unless `pages` says otherwise */
static const struct block
{
    uint32_t addr;
    uint8_t pages;
    bool writable;
} blocks[] =
{
    { GPIO1_BASE_ADDR,  4, true },
    { GPIO2_BASE_ADDR,  4, true },
    { GPIO3_BASE_ADDR,  4, true },
    { WDOG1_BASE_ADDR,  4, true },
    { GPT1_BASE_ADDR,   4, true },
    { SRTC_BASE_ADDR,   4, true },
    { IOMUXC_BASE_ADDR, 4, true },
#if defined(PCM_YPR0N_SDMA) || defined(YPR0N_SD_DMA)
    { SDMA_BASE_ADDR,   4, true },
#endif

#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    { PLL1_BASE_ADDR,   4, true },      /* only cpufreq-imx37.c */
#else
    { PLL1_BASE_ADDR,   4, false },
#endif
    { PLL2_BASE_ADDR,   4, false },
#ifdef YPR0N_USB_HW /* pll3_run() in usb-ypr0n.c */
    { PLL3_BASE_ADDR,   1, true },
    { OTG_BASE_ADDR,    1, true },
#else
    { PLL3_BASE_ADDR,   4, false },
#endif
    { CCM_BASE_ADDR,    4, true },
    { GPC_BASE_ADDR,    4, true },
    { CSPI3_BASE_ADDR,  4, true },
    { I2C2_BASE_ADDR,   4, true },
#if CONFIG_TUNER || defined(YPR0N_USB_HW) /* the cable is on I2C1 too */
    { I2C1_BASE_ADDR,   4, true },
#endif
    { AUDMUX_BASE_ADDR, 4, true },
#ifndef YPR0N_MENU /* only for sleep */
    { ESDCTL_BASE_ADDR, 1, false },
#endif
};

static const uint32_t small_mbs[] =
{
    AIPS1_BASE_ADDR, AIPS2_BASE_ADDR
};

/* The controller of the internal flash. MBoot leaves its write protection off,
 * so these are closed whatever the lists above say. Nothing else is in this
 * megabyte, nor in this page of 4 kB: the memory controller has its own two. */
#define FLASH_BUFFER    0x7fff0000
#define FLASH_SETTINGS  0xe3fdb000

void mmu_fill_tables(uint32_t *ttb, uint32_t *l2, uint32_t l2_pa)
{
    for (int i = 0; i < 4096; i++)
        ttb[i] = 0;
    for (int i = 0; i < MMU_SMALL_TABLES * 256; i++)
        l2[i] = 0;

    for (unsigned int i = 0; i < ARRAYLEN(sections); i++)
        for (unsigned int n = 0; n < sections[i].count; n++)
            ttb[sections[i].va / MB + n] =
                (sections[i].pa + n * MB) | sections[i].flags | SECTION;

    for (unsigned int t = 0; t < ARRAYLEN(small_mbs); t++)
    {
        ttb[small_mbs[t] / MB] = (l2_pa + t * 1024) | TABLE;

        for (unsigned int i = 0; i < ARRAYLEN(blocks); i++)
        {
            uint32_t addr = blocks[i].addr;
            if (addr / MB != small_mbs[t] / MB)
                continue;

            for (int p = 0; p < blocks[i].pages; p++, addr += 0x1000)
                l2[t * 256 + addr % MB / 0x1000] = addr | P_SMALL | P_DEVICE |
                    (blocks[i].writable ? P_RW : P_RO);
        }

        if (small_mbs[t] / MB == FLASH_SETTINGS / MB)
            l2[t * 256 + FLASH_SETTINGS % MB / 0x1000] = 0;
    }
    ttb[FLASH_BUFFER / MB] = 0;

#ifdef YPR0N_FLASH_READ
    /* Here instead, in a domain of its own that is off: mmu_flash_open() */
    const int f = MMU_DEVICE_TABLES - 1;
    const uint32_t page = NFC_AXI_BASE_ADDR % MB / 0x1000;
    ttb[NFC_AXI_BASE_ADDR / MB] = (l2_pa + f * 1024) | 1 << 5 | TABLE;
    for (int p = 0; p < 2; p++)
        l2[f * 256 + page + p] = (NFC_AXI_BASE_ADDR + p * 0x1000) | P_SMALL |
            P_SHARED_DEVICE | P_RW;
    l2[f * 256 + NFC_IP_MAP_ADDR % MB / 0x1000] = NFC_IP_BASE_ADDR | P_SMALL |
        P_DEVICE | P_RW;
#endif
}

void mmu_protect(uint32_t *ttb, uint32_t *l2, uint32_t l2_pa,
                 const struct mmu_range *ranges, int count)
{
    int used = MMU_DEVICE_TABLES;

    for (const struct mmu_range *r = ranges; r < ranges + count; r++)
        for (uint32_t addr = r->start; addr < r->end; addr += 0x1000)
        {
            uint32_t *entry = &ttb[addr / MB];

            if ((*entry & 3) == SECTION)
            {
                /* The same megabyte again, in pages */
                uint32_t s = *entry;
                for (int p = 0; p < 256; p++)
                    l2[used * 256 + p] = ((s & -MB) + p * 0x1000) | P_SMALL |
                        (s & S_CACHED) | (s >> 6 & 0x3f0) | (s >> 4 & P_XN);
                *entry = (l2_pa + used++ * 1024) | TABLE;
            }

            if ((*entry & 3) != TABLE)
                continue;

            uint32_t *page = &l2[((*entry & ~0x3ffu) - l2_pa) / 4 +
                                 addr % MB / 0x1000];
            if (*page)
                *page = r->flags ? *page | r->flags : 0;
        }
}

void mmu_prepare(void)
{
    /* From the linker script and crt0.S */
    extern char _textend[], _rodataend[], stack_guard[], irq_guard[],
                exc_guard[];
#define PAGE(p)     (uint32_t)(p), (uint32_t)(p) + 0x1000
#define IMAGE_MB    (IMAGE_BASE & -MB)
    const struct mmu_range ranges[] =
    {
        /* Nothing writes here once the MMU is on, so nothing ever has to
         * unlock it: the vectors and Rockbox's code, constants, page tables */
        { IMAGE_MB, (uint32_t)_textend, P_RO },
        { (uint32_t)_textend, (uint32_t)_rodataend, P_RO | P_XN },
        { TTB_BASE_ADDR, UNCACHED_TOP + MB, P_RO },
        /* and not through the uncached map either */
        { IMAGE_MB + NOCACHE_BASE, (uint32_t)_rodataend + NOCACHE_BASE, 0 },
        /* Variables and stacks. Codecs and plugins come after these. */
        { (uint32_t)_rodataend, RESERVED_START, P_XN },
        /* A page below each stack: one that grows too large stops there */
        { PAGE(stack_guard), 0 }, { PAGE(irq_guard), 0 }, { PAGE(exc_guard), 0 },
    };

    mmu_fill_tables((uint32_t *)TTB_BASE_ADDR, (uint32_t *)TTB_L2_BASE_ADDR,
                    TTB_L2_BASE_ADDR);
    mmu_protect((uint32_t *)TTB_BASE_ADDR, (uint32_t *)TTB_L2_BASE_ADDR,
                TTB_L2_BASE_ADDR, ranges, ARRAYLEN(ranges));
}

#define L2_REG(reg)     REG32(L2CC_BASE_ADDR + (reg))

/* The control register takes a write at once, but only changes when the buffers
 * are empty (L220 TRM, 3.3.3) */
static bool l2_wait_control(uint32_t value)
{
    for (int i = 0; i < 100000; i++)
        if ((L2_REG(L2_CACHE_CTL_REG) & 1) == value)
            return true;
    return false;
}

bool l2_enable(void)
{
    /* MBoot 0x484 and Linux's l2x0_init (kernel 0xc000b4fc). Those start with
     * an L2 that is off. If it is still on, the write to the auxiliary register
     * is refused (L220 TRM, 3.3.4): an abort that stays pending and ends every
     * WFI. And the invalidate would throw away what was written meanwhile. */
    L2_REG(L2_CACHE_CTL_REG) = 0;
    if (!l2_wait_control(0))
    {
        L2_REG(L2_CACHE_CTL_REG) = 1;
        return false;
    }
    L2_REG(L2_CACHE_AUX_CTL_REG) =
        (L2_REG(L2_CACHE_AUX_CTL_REG) & 0xfff00000) | 0x0003001b;
    L2_REG(L2_CACHE_INV_WAY_REG) = 0xff;

    unsigned long start = usec_timer();
    for (int i = 0; i < 1000000 && usec_timer() - start < 100000; i++)
    {
        if ((L2_REG(L2_CACHE_INV_WAY_REG) & 0xff) == 0)
        {
            L2_REG(L2_CACHE_CTL_REG) = 1;
            return l2_wait_control(1);
        }
    }

    return false; /* stays off, that is only slower */
}
