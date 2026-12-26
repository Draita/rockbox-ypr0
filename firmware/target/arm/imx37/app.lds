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

/* Rockbox itself:
 *  0x40008000  image, .bss      (up to RESERVED_START)
 *  0x40420000  audio buffer
 *              codec buffer, first used for the init code
 *              plugin buffer
 *  0x43f00000  frames, page tables */

ENTRY(start)
OUTPUT_FORMAT(elf32-littlearm)
OUTPUT_ARCH(arm)
STARTUP(target/arm/imx37/crt0.o)

#define PLUGIN_START    (UNCACHED_TOP - PLUGIN_BUFFER_SIZE)
#define CODEC_START     (PLUGIN_START - CODEC_SIZE)

MEMORY
{
    DRAM  : ORIGIN = IMAGE_BASE, LENGTH = RESERVED_START - IMAGE_BASE
    AUDIO : ORIGIN = RESERVED_END, LENGTH = CODEC_START - RESERVED_END
    INIT  : ORIGIN = CODEC_START, LENGTH = CODEC_SIZE
    PLUG  : ORIGIN = PLUGIN_START, LENGTH = PLUGIN_BUFFER_SIZE
}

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

    /DISCARD/ :
    {
        *(.eh_frame)
        *(.ARM.ex*)
        *(.note*)
    }

    /* Everything from here on is overwritten once the init code is copied */
    _noloaddram = .;

    .init :
    {
        . = ALIGN(4);
        _initstart = .;
        *(.init*)
        . = ALIGN(4);
        _initend = .;
    } > INIT AT> DRAM

    _initcopy = LOADADDR(.init);
    _imagesize = _initcopy + SIZEOF(.init) - _loadaddress;

    .stack _noloaddram (NOLOAD) :
    {
        . = ALIGN(0x1000);
        stack_guard = .;    /* not mapped, see mmu_prepare */
        . += 0x1000;
        *(.stack)
        stackbegin = .;
        . += 0x2000;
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

    .audiobuf (NOLOAD) :
    {
        audiobuffer = .;
        _audiobuffer = .;
    } > AUDIO

    .codec CODEC_START (NOLOAD) :
    {
        audiobufend = .;
        _audiobufend = .;
        codecbuf = .;
        _codecbuf = .;
    }

    .plugin PLUGIN_START (NOLOAD) :
    {
        pluginbuf = .;
        _pluginbuf = .;
    }
}

ASSERT(_imagesize + 8 <= IMAGE_MAX_SIZE, "Image too large for the loader")
