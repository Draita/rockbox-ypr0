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
 * The controller of the internal flash (NFC, version 3.1): reads pages, and
 * nothing else. Only in a build with -DYPR0N_FLASH_READ.
 *
 * Registers and bits are from Freescale's GPL header mxc_nd2.h, the part for the
 * i.MX37. Everything that is written, all in this file:
 *
 *   0x7fff1e00  command byte, or address byte << 16
 *   0x7fff1e04  chip << 8
 *   0x7fff1e0c  start: 1 command, 2 address, 8 page out, 0x10 ID, 0x20 status
 *   0xe3fdb000  LOCK command | chip << 20 | bits 16-17 as found
 *   0xe3fdb014  only bit 3 (ECC on), and only if MBoot left it off
 *   0xe3fdb018  bit 31 to 0 (done)
 *
 * 0xe3fdb000 is the write protection. MBoot leaves all chips unlocked, and so
 * does Samsung's code with every read. Here they are locked first: then the
 * controller itself refuses to program or erase, whatever this program does.
 * Bits 0-2 are the command (1 lock-tight, 2 lock, 4 unlock), 20-22 the chip it
 * is for, 16-17 the protection of the controller's own page buffer, which has
 * nothing to do with the flash. Bits 3-14 show the state of each chip, three
 * bits a chip. The unlock range (+4) is never touched.
 */

#include "config.h"

#ifdef YPR0N_FLASH_READ

#include <stdbool.h>
#include <stddef.h>
#include "system.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"
#include "mmu-imx37.h"
#include "nfc-imx37.h"

#define NFC_BUF         ((volatile uint32_t *)(uintptr_t)NFC_AXI_BASE_ADDR)
#define NFC_SPARE       ((volatile uint32_t *)(uintptr_t) \
                         (NFC_AXI_BASE_ADDR + 0x1000))
#define SPARE_STEP      16      /* words from one sector's spare to the next */
#define NFC_CMD         REG32(NFC_AXI_BASE_ADDR + 0x1e00)
#define NFC_CONFIG1     REG32(NFC_AXI_BASE_ADDR + 0x1e04)
#define NFC_ECC_STATUS  REG32(NFC_AXI_BASE_ADDR + 0x1e08)
#define NFC_LAUNCH      REG32(NFC_AXI_BASE_ADDR + 0x1e0c)
#define NFC_WRPROT      REG32(NFC_IP_MAP_ADDR + 0x00)
#define NFC_CONFIG2     REG32(NFC_IP_MAP_ADDR + 0x14)
#define NFC_IPC         REG32(NFC_IP_MAP_ADDR + 0x18)

#define WRPROT_LOCK     2u
#define WRPROT_COMMAND  7u
#define WRPROT_BUFFER   (3u << 16)
/* What it shows for each chip: 2 locked, 6 not locked, seen on a player */
#define WRPROT_SHOWN(v, c) ((v) >> (3 + 3 * (c)) & 7)
#define WRPROT_CHIP(c)  ((uint32_t)(c) << 20)
#define IPC_DONE        (1u << 31)

/* What MBoot sets: pages of 4096 + 218 bytes, five address bytes, ECC on */
#define CONFIG2_MBOOT   0x006d110au
#define CONFIG2_ECC     (1u << 3)

enum { RUN_COMMAND = 1, RUN_ADDRESS = 2, RUN_PAGE = 8, RUN_ID = 0x10,
       RUN_STATUS = 0x20 };

enum { READ_START = 0x00, READ_GO = 0x30, READ_STATUS = 0x70, READ_ID = 0x90 };

#define STATUS_READY    0x40
#define MAX_REPAIRED    8       /* bits per sector; more is a failure */
#define MAX_CHIPS       4

/* The ready/busy pin of each chip, as in Samsung's NAND_Read */
static const struct { uint8_t port, pin; } ready_pins[MAX_CHIPS] =
{
    { 2, 7 }, { 3, 10 }, { 1, 3 }, { 3, 4 }
};

/* Samsung chips with 4 kB pages, 128 to a block, and two bits per cell. 2 GB, or
 * two of those stacked: one chip here, with twice the blocks. */
static const struct { uint8_t id[2], banks; } types[] =
{
    { { 0xd5, 0x14 }, 1 }, { { 0xd7, 0x55 }, 2 }, { { 0xd7, 0xd5 }, 2 },
};

static int banks_per_chip, bank_count;
static int chips_there;     /* so many must show as locked, the first always */
/* Something didn't answer. What it does later is unknown, so nothing more is
 * asked until the next nfc_open(). */
static bool failed = true;

static bool run(uint32_t what)
{
    if (failed)
        return false;
    /* One that is left over would look like the answer */
    if (NFC_IPC & IPC_DONE)
        NFC_IPC &= ~IPC_DONE;
    NFC_LAUNCH = what;
    for (int i = 0; i < 2000; i++)
    {
        if (NFC_IPC & IPC_DONE)
        {
            NFC_IPC &= ~IPC_DONE;
            return true;
        }
        udelay(1);
    }
    failed = true;
    return false;
}

static bool address(uint8_t byte)
{
    NFC_CMD = (uint32_t)byte << 16;
    return run(RUN_ADDRESS);
}

/* Locks the chip, and selects it. False if it doesn't show as locked. */
static bool select_chip(int chip)
{
    if (failed)
        return false;
    NFC_WRPROT = (NFC_WRPROT & WRPROT_BUFFER) | WRPROT_CHIP(chip) | WRPROT_LOCK;

    uint32_t now = NFC_WRPROT;
    if ((now & WRPROT_COMMAND) != WRPROT_LOCK ||
        (now & WRPROT_CHIP(7)) != WRPROT_CHIP(chip) ||
        ((chip == 0 || chip < chips_there) &&
         WRPROT_SHOWN(now, chip) != WRPROT_LOCK))
    {
        failed = true;
        return false;
    }

    NFC_CONFIG1 = (uint32_t)chip << 8;
    return true;
}

/* The only place that sends a command to a chip */
static bool command(uint8_t cmd)
{
    if (cmd != READ_START && cmd != READ_GO && cmd != READ_STATUS &&
        cmd != READ_ID)
        return false;
    if ((NFC_WRPROT & WRPROT_COMMAND) != WRPROT_LOCK)
    {
        failed = true;
        return false;
    }
    NFC_CMD = cmd;
    return run(RUN_COMMAND);
}

static bool wait_ready(int chip)
{
    /* The pin goes low within 0.1 us. A read takes about 60. */
    udelay(1);
    for (int i = 0; i < 10000; i++)
    {
        if (gpio_read(ready_pins[chip].port, ready_pins[chip].pin))
            return true;
        udelay(1);
    }
    failed = true;
    return false;
}

static bool read_id(int chip, uint8_t id[3])
{
    /* An empty place may leave the buffer as it was, with the last chip's ID.
     * Not a register: this is the controller's own memory. */
    NFC_BUF[0] = 0;
    if (!select_chip(chip) || !command(READ_ID) || !address(0) || !run(RUN_ID))
        return false;
    uint32_t w = NFC_BUF[0];
    id[0] = w;
    id[1] = w >> 8;
    id[2] = w >> 16;
    return true;
}

static bool is_ready(int chip)
{
    return select_chip(chip) && command(READ_STATUS) && run(RUN_STATUS) &&
           (NFC_BUF[0] & STATUS_READY);
}

static const char *open_chips(int *banks)
{
    uint8_t id[3], first[3] = { 0 };
    int chips = 0;

    if ((NFC_CONFIG2 | CONFIG2_ECC) != CONFIG2_MBOOT)
        return "not set up as by MBoot";

    /* All of them, also those that may not be there, before any command */
    for (int chip = 0; chip < MAX_CHIPS; chip++)
        if (!select_chip(chip))
            return "can't be locked";

    if (!(NFC_CONFIG2 & CONFIG2_ECC))
    {
        NFC_CONFIG2 |= CONFIG2_ECC;
        if (NFC_CONFIG2 != CONFIG2_MBOOT)
            return "no error correction";
    }

    for (; chips < MAX_CHIPS; chips++)
    {
        if (!read_id(chips, id))
            return "no answer";
        if (id[0] != 0xec)
            break;
        /* From here on this chip has to show it. All of them once more, as a
         * lock could be for one chip only. */
        chips_there = chips + 1;
        for (int i = 0; i <= chips; i++)
            if (WRPROT_SHOWN(NFC_WRPROT, i) != WRPROT_LOCK)
                return "a chip isn't locked";
        if (chips == 0)
        {
            first[1] = id[1];
            first[2] = id[2];
        }
        else if (id[1] != first[1] || id[2] != first[2])
            return "different chips";
        if (!is_ready(chips))
            return "chip is busy";
    }
    if (chips == 0)
        return "no chip found";

    for (unsigned int i = 0; i < ARRAYLEN(types); i++)
        if (types[i].id[0] == first[1] && types[i].id[1] == first[2])
        {
            banks_per_chip = types[i].banks;
            *banks = bank_count = chips * banks_per_chip;
            return NULL;
        }
    return "unknown chip";
}

const char *nfc_open(int *banks)
{
    bank_count = chips_there = 0;
    failed = false;
    if (!ccm_gate_is_on(CG_EMI_SLOW))
        return "its clock is off";

    mmu_flash_open(true);
    const char *why = open_chips(banks);
    mmu_flash_open(false);
    if (why)
        failed = true;
    return why;
}

static bool load_page(int chip, uint32_t page)
{
    return select_chip(chip) && command(READ_START) &&
           address(0) && address(0) &&
           address(page) && address(page >> 8) && address(page >> 16) &&
           command(READ_GO) && wait_ready(chip) && run(RUN_PAGE);
}

static unsigned int bad_sectors(void)
{
    uint32_t status = NFC_ECC_STATUS;
    unsigned int bad = 0;

    for (int i = 0; i < NFC_PAGE_SECTORS; i++, status >>= 4)
        if ((status & 15) > MAX_REPAIRED)
            bad |= 1 << i;
    return bad;
}

static bool is_blank(void)
{
    for (int i = 0; i < NFC_PAGE_SECTORS; i++)
        for (int w = 0; w < 6; w++)
            if (NFC_SPARE[i * SPARE_STEP + w] != 0xffffffff)
                return false;
    return true;
}

static unsigned int read_page(int bank, uint32_t page, void *data,
                              struct nfc_spare *spare)
{
    if (bank < 0 || bank >= bank_count ||
        page >= NFC_BANK_BLOCKS * NFC_BLOCK_PAGES)
        return NFC_FAILED;

    int chip = bank / banks_per_chip;
    page += bank % banks_per_chip * NFC_BANK_BLOCKS * NFC_BLOCK_PAGES;

    unsigned int result = 0;
    for (int tries = 0; tries < 2; tries++)
    {
        if (!load_page(chip, page))
            return NFC_FAILED;
        result = bad_sectors();
        if (!result)
            break;
    }

    if (data)
        for (int i = 0; i < NFC_PAGE_SIZE / 4; i++)
            ((uint32_t *)data)[i] = NFC_BUF[i];
    if (spare)
        for (int i = 0; i < 5; i++)
            spare->word[i] = NFC_SPARE[(i + 1) * SPARE_STEP];

    return result ? result : is_blank() ? NFC_BLANK : 0;
}

bool nfc_gave_up(void)
{
    return failed;
}

unsigned int nfc_read_page(int bank, uint32_t page, void *data,
                           struct nfc_spare *spare)
{
    if (failed)
        return NFC_FAILED;
    mmu_flash_open(true);
    unsigned int result = read_page(bank, page, data, spare);
    mmu_flash_open(false);
    return result;
}

#ifdef YPR0N_FLASH_PROBE

/** One step at a time, for the test program. Only chip 0. **/

void nfc_probe_look(uint32_t settings[7])
{
    mmu_flash_open(true);
    for (int i = 0; i < 7; i++)
        settings[i] = REG32(NFC_IP_MAP_ADDR + 4 * i);
    mmu_flash_open(false);
}

const char *nfc_probe_lock(uint32_t *shown)
{
    bank_count = 0;
    failed = false;
    if (!ccm_gate_is_on(CG_EMI_SLOW))
        return "its clock is off";

    mmu_flash_open(true);
    const char *why = NFC_CONFIG2 != CONFIG2_MBOOT ?
                        "not set up as by MBoot" :
                      !select_chip(0) ? "not locked" : NULL;
    *shown = NFC_WRPROT;
    mmu_flash_open(false);
    if (why)
        failed = true;
    return why;
}

const char *nfc_probe_id(uint8_t raw[8])
{
    uint8_t id[3];

    if (failed)
        return "not locked";
    mmu_flash_open(true);
    const char *why = read_id(0, id) ? NULL : "no answer";
    uint32_t w[2] = { NFC_BUF[0], NFC_BUF[1] };
    mmu_flash_open(false);
    for (int i = 0; i < 8; i++)
        raw[i] = w[i / 4] >> i % 4 * 8;
    if (why)
        return why;

    for (unsigned int i = 0; i < ARRAYLEN(types); i++)
        if (id[0] == 0xec && types[i].id[0] == id[1] && types[i].id[1] == id[2])
        {
            banks_per_chip = types[i].banks;
            bank_count = 1;
            return NULL;
        }
    failed = true;
    return "unknown chip";
}

uint32_t nfc_probe_ecc(void)
{
    mmu_flash_open(true);
    uint32_t status = NFC_ECC_STATUS;
    mmu_flash_open(false);
    return status;
}

#endif /* YPR0N_FLASH_PROBE */

#endif /* YPR0N_FLASH_READ */
