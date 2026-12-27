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

#ifndef NFC_IMX37_H
#define NFC_IMX37_H

#include <stdbool.h>
#include <stdint.h>

/* The internal flash, read only. Only in a build with -DYPR0N_FLASH_READ, see
 * docs/YPR0-FLASH.md. There is no way to program or erase anything here. */

#define NFC_PAGE_SIZE       4096
#define NFC_PAGE_SECTORS    8
#define NFC_BLOCK_PAGES     128
#define NFC_BANK_BLOCKS     4096
#define NFC_MAX_BANKS       8

/* A page that was never written since its block was erased */
#define NFC_BLANK           0x100
/* The controller doesn't answer, or isn't locked any more: nothing was read */
#define NFC_FAILED          0x200
/* Otherwise: bit n for a sector (512 bytes and its spare) beyond repair */
#define NFC_BAD_SECTORS     0xff

/* The spare bytes that the software uses. Each word is protected together with
 * the sector it belongs to: word[n] with sector n + 1. */
struct nfc_spare
{
    uint32_t word[5];
};

/* NULL and the number of banks, or why the flash can't be read */
const char *nfc_open(int *banks);
/* After one NFC_FAILED every page is NFC_FAILED, until nfc_open() again */
/* That is so now */
bool nfc_gave_up(void);
/* Either of data (word aligned) and spare may be NULL */
unsigned int nfc_read_page(int bank, uint32_t page, void *data,
                           struct nfc_spare *spare);

#ifdef YPR0N_FLASH_PROBE
/* For flash-probe.c, in this order. NULL, or why not to go on. */
void nfc_probe_look(uint32_t settings[7]);      /* 0xe3fdb000 to +0x18 */
const char *nfc_probe_lock(uint32_t *shown);    /* what the register shows */
const char *nfc_probe_id(uint8_t raw[8]);       /* then nfc_read_page() works */
uint32_t nfc_probe_ecc(void);                   /* 4 bits a sector, last page */
#endif

#endif /* NFC_IMX37_H */
