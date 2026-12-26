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
#define MMU_DEVICE_TABLES   2
#define MMU_GUARDS          3   /* each may need a table of its own */
#define MMU_SMALL_TABLES    (MMU_DEVICE_TABLES + MMU_GUARDS)
void mmu_fill_tables(uint32_t *ttb, uint32_t *l2, uint32_t l2_pa);
/* Then take these pages of the RAM out of the map */
void mmu_add_guards(uint32_t *ttb, uint32_t *l2, uint32_t l2_pa,
                    const uint32_t guards[MMU_GUARDS]);
/* The same for the real tables. For crt0: runs without MMU, uses no .bss */
void mmu_prepare(void);
/* Set up and switch on the L2 cache. False if it did not react. */
bool l2_enable(void);

#endif /* MMU_IMX37_H */
