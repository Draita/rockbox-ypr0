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
#define __ASSEMBLER__
#include "config.h"
#include "cpu.h"

/* The test program. Same layout as Rockbox itself, but small. */

ENTRY(start)
OUTPUT_FORMAT(elf32-littlearm)
OUTPUT_ARCH(arm)
STARTUP(target/arm/imx37/crt0.o)

MEMORY
{
    DRAM : ORIGIN = IMAGE_BASE, LENGTH = RESERVED_START - IMAGE_BASE
}

/* Stages whose owner has not defined them */
PROVIDE(stage_screen = stage_not_built);
PROVIDE(stage_sd     = stage_not_built);
PROVIDE(stage_audio  = stage_not_built);
PROVIDE(stage_sleep  = stage_not_built);

SECTIONS
{
    .text :
    {
        loadaddress = .;
        _loadaddress = .;
        *(.init.text)
        *(.text*)
        *(.icode*)
        *(.glue_7)
        *(.glue_7t)
        . = ALIGN(0x1000);
        _textend = .;       /* read only up to here, see mmu_prepare */
    } > DRAM

    .rodata :
    {
        *(.rodata*)
        *(.irodata*)
        . = ALIGN(0x1000);
        _rodataend = .;     /* read only and not executable */
    } > DRAM

    .data :
    {
        *(.data*)
        *(.idata*)
        *(.ncdata*)
        . = ALIGN(0x4);
    } > DRAM

    _imagesize = . - _loadaddress;

    /DISCARD/ :
    {
        *(.eh_frame)
        *(.ARM.ex*)
        *(.note*)
    }

    .stack (NOLOAD) :
    {
        . = ALIGN(0x1000);
        stack_guard = .;    /* not mapped, see mmu_prepare */
        . += 0x1000;
        *(.stack)
        stackbegin = .;
        . += 0x4000;
        stackend = .;
    } > DRAM

    .bss (NOLOAD) :
    {
        _edata = .;
        *(.bss*)
        *(.ibss*)
        *(COMMON)
        . = ALIGN(CACHEALIGN_SIZE);
    } > DRAM

    .ncbss . + NOCACHE_BASE (NOLOAD) :
    {
        *(.ncbss*)
        . = ALIGN(CACHEALIGN_SIZE);
    } AT> DRAM

    .endaddr . - NOCACHE_BASE (NOLOAD) :
    {
        _end = .;
    } > DRAM
}

ASSERT(_imagesize + 8 <= IMAGE_MAX_SIZE, "Image too large for the loader")
#ifdef YPR0N_MENU
ASSERT(_end <= GUARD_HEAP_BASE, "The image and its .bss reach the guard's memory")
#endif
