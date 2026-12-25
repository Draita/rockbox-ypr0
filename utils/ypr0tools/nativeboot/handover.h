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
/* What r0native.c leaves for handover.S: one block of memory with the code,
 * this structure and the list of pages */
#ifndef HANDOVER_H
#define HANDOVER_H

#define HO_ORDER        2           /* 16 kB */
#define HO_ARGS         0x800       /* offset of struct handover */
#define HO_LIST         0x1000      /* offset of the list */
#define HO_LIST_MAX     1536

#define HO_SUM          0
#define HO_PAGES        4
#define HO_FLAGS        8
#define HO_L2_WAYS      12

#define HO_SDMA_ON      1           /* these have a clock */
#define HO_ESDHC1_ON    2

#ifndef __ASSEMBLER__
struct handover { unsigned int sum, pages, flags, l2_ways; };
struct ho_page { unsigned int src, dst; };  /* physical */
extern const char handover_start[], handover_end[];
#endif

#endif /* HANDOVER_H */
