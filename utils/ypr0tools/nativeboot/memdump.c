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
/* Adds the values of hardware registers to a file:
 *     memdump <output> <list>...
 * A line in a list is "address, count, name": hexadecimal address, number of
 * 32-bit registers; # starts a comment. Only reads, and only what is in the
 * table below: blocks whose clock can be checked, without FIFOs and without
 * registers that change when they are read. The power chip comes first, through
 * its driver. The name of every block is on the card before the block is read:
 * if the player hangs, the last line tells where. */

#define _FILE_OFFSET_BITS 64
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef ROOT /* for tests on a PC */
#define ROOT ""
#endif

#define CCM         0xe3f8c000u
#define PAGE        4096u
#define G(n, shift) ((n) << 8 | (shift) | 0x8000) /* clock gate in CCGRn */

/* Clock gates are from the kernel's table of clocks (c022a6f8 and on). Where
 * there is none, the kernel uses the block without switching on a clock, or
 * (AUDMUX) Freescale's code does. */
static const struct block
{
    unsigned start, end;
    unsigned short gate[2];
    unsigned char width;        /* bytes */
    const char *name;
} blocks[] =
{
    { 0xb0000000, 0xb0000108, { 0 }, 4, "L2" },
    { 0xb0800000, 0xb0800e00, { 0 }, 4, "TZIC" },
    { 0xc3f84000, 0xc3f84020, { 0 }, 4, "GPIO1" },
    { 0xc3f88000, 0xc3f88020, { 0 }, 4, "GPIO2" },
    { 0xc3f8c000, 0xc3f8c020, { 0 }, 4, "GPIO3" },
    { 0xc3f98000, 0xc3f98008, { 0 }, 2, "WDOG1" },
    { 0xc3fa0000, 0xc3fa0028, { G(2, 14), G(2, 16) }, 4, "GPT" },
    { 0xc3fa4000, 0xc3fa4040, { G(4, 26) }, 4, "SRTC" },
    { 0xc3fa8000, 0xc3fa8800, { 0 }, 4, "IOMUX" },
    /* not 0x28 (cleared by reading), 0x44-0x4c (once) */
    { 0xc3fb4000, 0xc3fb4028, { G(5, 0) }, 4, "SDMA" },
    { 0xc3fb402c, 0xc3fb4044, { G(5, 0) }, 4, "SDMA" },
    { 0xc3fb4100, 0xc3fb4180, { G(5, 0) }, 4, "SDMA" },
    { 0xc3fb4200, 0xc3fb42c0, { G(5, 0) }, 4, "SDMA" },
    { 0xc3fd4000, 0xc3fd41d0, { G(2, 22), G(2, 24) }, 4, "USB" },
    /* not 0x20 (data) */
    { 0xc0004000, 0xc0004020, { G(2, 26), G(2, 28) }, 4, "eSDHC1" },
    { 0xc0004024, 0xc0004048, { G(2, 26), G(2, 28) }, 4, "eSDHC1" },
    /* not 0x00-0x0c (data), 0x14 (status, reading clears errors) */
    { 0xc0014010, 0xc0014014, { G(3, 18), G(5, 2) }, 4, "SSI2" },
    { 0xc0014018, 0xc0014038, { G(3, 18), G(5, 2) }, 4, "SSI2" },
    { 0xc0014048, 0xc0014054, { G(3, 18), G(5, 2) }, 4, "SSI2" },
    { 0xe3fcc010, 0xe3fcc014, { G(3, 14) }, 4, "SSI1" },
    { 0xe3fcc018, 0xe3fcc038, { G(3, 14) }, 4, "SSI1" },
    { 0xe3fcc048, 0xe3fcc054, { G(3, 14) }, 4, "SSI1" },
    { 0xc003c000, 0xc003c040, { G(5, 2) }, 4, "SPBA" },
    { 0xe3f80000, 0xe3f80028, { 0 }, 4, "PLL1" },
    { 0xe3f84000, 0xe3f84028, { 0 }, 4, "PLL2" },
    { 0xe3f88000, 0xe3f88028, { 0 }, 4, "PLL3" },
    { 0xe3f8c000, 0xe3f8c0a0, { 0 }, 4, "CCM" },
    { 0xe3f90000, 0xe3f902e0, { G(5, 30) }, 4, "GPC" },
    { 0xe3f94000, 0xe3f94014, { 0 }, 4, "SRC" },
    /* not 0x00 (received data) */
    { 0xe3fa8008, 0xe3fa8020, { G(4, 22) }, 4, "CSPI3" },
    /* not 0x10 (data) */
    { 0xe3fc4000, 0xe3fc4010, { G(1, 30) }, 2, "I2C2 (power chip)" },
    { 0xe3fc8000, 0xe3fc8010, { G(1, 28) }, 2, "I2C1 (radio)" },
    { 0xe3fd0000, 0xe3fd0040, { 0 }, 4, "AUDMUX" },
    { 0xe3fd8000, 0xe3fd8110, { 0 }, 4, "M4IF" },
    { 0xe3fd9000, 0xe3fd9040, { 0 }, 4, "ESDCTL" },
    /* The IPU's own parts for the screen. Its memories only with ipu_clk. */
    { 0x9e000000, 0x9e000300, { G(4, 30) }, 4, "IPU" },
    { 0x9e008000, 0x9e008100, { G(4, 30) }, 4, "IPU IDMAC" },
    /* the kernel uses DI0 for the panel with only ipu_clk on */
    { 0x9e040000, 0x9e040180, { G(4, 30) }, 4, "IPU DI0" },
    { 0x9e048000, 0x9e048180, { G(4, 30), G(4, 28) }, 4, "IPU DI1" },
    { 0x9e058000, 0x9e0581d0, { G(4, 30) }, 4, "IPU DC" },
    { 0x9e060000, 0x9e060030, { G(4, 30) }, 4, "IPU DMFC" },
    { 0x9f000000, 0x9f002800, { G(4, 30) }, 4, "IPU CPMEM" },
    { 0x9f040000, 0x9f040100, { G(4, 30) }, 4, "IPU SRM" },
    { 0x9f080000, 0x9f080400, { G(4, 30) }, 4, "IPU DC template" },
};

static int mem_fd;
static const volatile unsigned char *ccm;

static const struct block *find_block(unsigned addr)
{
    for (unsigned i = 0; i < sizeof blocks / sizeof *blocks; i++)
        if (addr >= blocks[i].start && addr < blocks[i].end)
            return &blocks[i];
    return 0;
}

/* Clock on in run mode? Asked again for every register: a driver can switch
 * it off at any time, which leaves a gap of a microsecond. */
static int clock_on(const struct block *b)
{
    for (int i = 0; i < 2; i++)
    {
        unsigned g = b->gate[i];

        if (g && !(*(const volatile unsigned *)(ccm + 0x88 + (g >> 8 & 15) * 4)
                   >> (g & 0xff & ~0x80) & 1))
            return 0;
    }
    return 1;
}

static const volatile unsigned char *map(unsigned addr)
{
    void *p = mmap(0, PAGE, PROT_READ, MAP_SHARED, mem_fd,
                   (off_t)(addr & ~(PAGE - 1)));

    return p == MAP_FAILED ? 0 : p;
}

/* Everything so far must be on the card before the next read */
static void save(FILE *out)
{
    if (fflush(out) || fsync(fileno(out)))
    {
        perror("can't save");
        exit(1);
    }
}

/* AS3543 through afe.ko, which shares the kernel's lock for the bus. The
 * kernel gives an old value if the chip doesn't answer. */
struct afe_req { unsigned char reg, subreg, value; } __attribute__((packed));
#define AFE_READ        0x80034102
#define AFE_READ_SUB    0x80034103

static void dump_chip(FILE *out)
{
    int fd = open(ROOT "/dev/afe", O_RDONLY);

    fprintf(out, "\n# power chip\n");
    save(out);
    for (int reg = 0; reg < 0x40; reg++)
    {
        /* 0x17-0x1b have sub-registers 1-7 */
        int subs = reg >= 0x17 && reg <= 0x1b ? 7 : 0;

        /* interrupt bits, reading may clear them */
        if (reg == 0x23 || reg == 0x24 || reg == 0x26 || reg == 0x27)
            continue;
        for (int sub = subs ? 1 : 0; sub <= subs; sub++)
        {
            struct afe_req r = { reg, sub, 0 };

            if (ioctl(fd, subs ? AFE_READ_SUB : AFE_READ, &r) < 0)
                fprintf(out, "chip %02x.%d --\n", reg, sub);
            else
                fprintf(out, "chip %02x.%d %02x\n", reg, sub, r.value);
        }
    }
    if (fd >= 0)
        close(fd);
}

static void dump(FILE *out, unsigned addr, unsigned count, const char *name)
{
    const volatile unsigned char *page = 0;
    unsigned mapped = 0;

    fprintf(out, "\n# %s: %u from %08x\n", name, count, addr);
    save(out);
    for (; count; count--, addr += 4)
    {
        const struct block *b = find_block(addr);

        if (!b)
        {
            fprintf(out, "%08x -------- not allowed\n", addr);
            continue;
        }
        if (!page || (addr & ~(PAGE - 1)) != mapped)
        {
            if (page)
                munmap((void *)page, PAGE);
            mapped = addr & ~(PAGE - 1);
            page = map(addr);
        }
        if (!page)
            fprintf(out, "%08x -------- can't map\n", addr);
        else if (!clock_on(b))
            fprintf(out, "%08x -------- %s: clock is off\n", addr, b->name);
        else if (b->width == 2) /* two registers in one word */
        {
            unsigned lo = *(const volatile unsigned short *)(page + addr % PAGE);
            unsigned hi = *(const volatile unsigned short *)
                          (page + addr % PAGE + 2);

            fprintf(out, "%08x %04x%04x %s\n", addr, hi, lo, b->name);
        }
        else
            fprintf(out, "%08x %08x %s\n", addr,
                    *(const volatile unsigned *)(page + addr % PAGE), b->name);
    }
    if (page)
        munmap((void *)page, PAGE);
}

static int read_list(FILE *out, const char *path)
{
    FILE *f = fopen(path, "r");
    char line[256], name[128];
    unsigned addr, count;
    int bad = 0;

    if (!f)
    {
        perror(path);
        return 1;
    }
    for (int n = 1; fgets(line, sizeof line, f); n++)
    {
        int got;

        line[strcspn(line, "#\r\n")] = 0;
        if (!line[strspn(line, " \t")])
            continue;
        for (char *p = line; (p = strchr(p, ',')); )
            *p = ' ';
        got = sscanf(line, "%x %i %127[^\n]", &addr, (int *)&count, name);
        if (got < 2 || addr & 3 || !count || count > 4096 ||
            addr + count * 4 < addr)
        {
            fprintf(stderr, "%s:%d: can't read this line\n", path, n);
            bad = 1;
            continue;
        }
        dump(out, addr, count, got == 3 ? name : "no name");
    }
    fclose(f);
    return bad;
}

int main(int argc, char **argv)
{
    int bad = 0;
    FILE *out;

    if (argc < 3)
    {
        fprintf(stderr, "usage: memdump <output> <list>...\n");
        return 2;
    }
    mem_fd = open(ROOT "/dev/mem", O_RDONLY | O_SYNC);
    if (mem_fd < 0 || !(ccm = map(CCM)))
    {
        perror("/dev/mem");
        return 1;
    }
    out = fopen(argv[1], "a");
    if (!out)
    {
        perror(argv[1]);
        return 1;
    }
    fprintf(out, "\n=== new report\n");
    dump_chip(out);
    for (int i = 2; i < argc; i++)
        bad |= read_list(out, argv[i]);
    fprintf(out, "\n=== complete\n");
    save(out);
    fclose(out);
    return bad;
}
