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
#ifndef MMU_IMX37_H
#define MMU_IMX37_H

#include <stdbool.h>
#include <stdint.h>
#include "imx37.h"

/* Everything is mapped at its physical address, apart from an uncached copy
 * of RAM at + NOCACHE_BASE and the vectors at 0. */
#define UNCACHED_ADDR(a) \
    ((typeof(a))((uintptr_t)(a) >= UNCACHED_TOP ? (uintptr_t)(a) : \
                 (uintptr_t)(a) + NOCACHE_BASE))

static inline unsigned long addr_virt_to_phys(unsigned long addr)
{
    return addr >= DRAM_BASE + NOCACHE_BASE &&
           addr < DRAM_BASE + NOCACHE_BASE + DRAM_SIZE ?
                addr - NOCACHE_BASE : addr;
}

/* Fill the first level table (4096 words) and the small tables (256 words
 * each, MMU_SMALL_TABLES of them) that will be used at physical l2_pa */
#ifdef YPR0N_FLASH_READ
#define MMU_DEVICE_TABLES   3 /* the last one for the internal flash */
#else
#define MMU_DEVICE_TABLES   2
#endif
#define MMU_SMALL_TABLES    (MMU_DEVICE_TABLES + 11) /* image twice, page tables */
void mmu_fill_tables(uint32_t *ttb, uint32_t *l2, uint32_t l2_pa);
/* Then take rights away from whole pages of it. What isn't mapped stays so. */
struct mmu_range
{
    uint32_t start, end;
    uint32_t flags;     /* P_RO, P_XN, 0 = not mapped */
};
void mmu_protect(uint32_t *ttb, uint32_t *l2, uint32_t l2_pa,
                 const struct mmu_range *ranges, int count);
/* The same for the real tables. For crt0: runs without MMU, uses no .bss */
void mmu_prepare(void);
/* Why an access was refused, from the fault status register */
static inline const char *mmu_fault_name(uint32_t status)
{
    switch (status & 0x40f)
    {
        case 0x5: case 0x7: return "not mapped";
        case 0xd: case 0xf: return "protected";
#ifdef YPR0N_FLASH_READ
        case 0x9: case 0xb: return "flash is closed";
#endif
        default:            return "other fault";
    }
}
#ifdef YPR0N_FLASH_READ
/* The pages of the flash controller are in domain 1, which is off except
 * between these two calls. Only nfc-imx37.c may use this, and not sleep. */
static inline void mmu_flash_open(bool on)
{
    asm volatile (
        "mcr p15, 0, %0, c7, c10, 4\n"  /* what was written gets there first */
        "mcr p15, 0, %1, c3, c0, 0\n"   /* domain 0 as in crt0.S */
        "mcr p15, 0, %0, c7, c5, 4\n"   /* from the next instruction on */
        : : "r"(0), "r"(on ? 1 | 1 << 2 : 1) : "memory");
}
#endif
/* Set up and switch on the L2 cache. False if it did not react. */
bool l2_enable(void);

#endif /* MMU_IMX37_H */
