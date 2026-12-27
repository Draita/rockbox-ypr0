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


/* The first look at the internal flash on a player, in steps. Reading only, for
 * a test program built with -DYPR0N_FLASH_READ -DYPR0N_FLASH_PROBE, see
 * docs/YPR0-FLASH.md. One step per start. Each does those before it again and
 * stops at the first surprise. What is about to be done is always in the log
 * before it happens. */

#include "config.h"

#ifdef YPR0N_FLASH_PROBE
#ifndef YPR0N_FLASH_READ
#error "Needs YPR0N_FLASH_READ too"
#endif

#include "string.h"
#include "system.h"
#include "kernel.h"
#include "button.h"
#include "adc.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"
#include "nfc-imx37.h"
#include "console-ypr0n.h"
#include "loader-info.h"
#include "../../../../../bootloader/ypr0n-stages.h"

#define MIN_BATTERY     3623    /* mV, 40%, as nativeboot.c */
#define STEPS           4

static bool safe_to_go(void)
{
    const struct loader_info *info = loader_info_get();
    int mv = adc_read(ADC_BATTERY) * ADC_BATTERY_MV;

    con_printf("Battery %d mV, loader %d mV\n", mv,
               info ? info->battery_mv : 0);
    if (gpio_read(1, 26))
        con_printf("BAD: take the cable out\n");
    else if (mv < MIN_BATTERY || !info || info->battery_mv < MIN_BATTERY)
        con_printf("BAD: battery below 40%%\n");
    else
        return true;
    return false;
}

static bool good(const char *why)
{
    if (why)
        con_printf("BAD: %s\n", why);
    return !why;
}

static bool look(void)
{
    uint32_t v[7];

    con_printf("CCGR5 %08lx\n", (unsigned long)REG32(CCM_BASE_ADDR + 0x9c));
    con_printf("ready pins %d %d %d %d\n", gpio_read(2, 7), gpio_read(3, 10),
               gpio_read(1, 3), gpio_read(3, 4));
    if (!ccm_gate_is_on(CG_EMI_SLOW))
        return good("its clock is off");

    con_printf("reading the settings\n");
    nfc_probe_look(v);
    for (int i = 0; i < 7; i++)
        con_printf("+%02x %08lx\n", 4 * i, (unsigned long)v[i]);
    return good(v[5] == 0x006d110a ? NULL : "+14 is not as MBoot sets it");
}

static bool lock(void)
{
    uint32_t shown = 0;

    con_printf("locking chip 0\n");
    const char *why = nfc_probe_lock(&shown);
    con_printf("+00 now %08lx\n", (unsigned long)shown);
    return good(why);
}

static bool id(void)
{
    uint8_t raw[8] = { 0 };

    con_printf("asking for the ID\n");
    const char *why = nfc_probe_id(raw);
    con_printf("ID");
    for (int i = 0; i < 8; i++)
        con_printf(" %02x", raw[i]);
    con_printf("\n");
    return good(why);
}

static bool signature(void)
{
    static uint8_t page[NFC_PAGE_SIZE] __attribute__((aligned(32)));
    struct nfc_spare spare;

    con_printf("reading page 127 of block 0\n");
    unsigned long start = usec_timer();
    unsigned int result = nfc_read_page(0, NFC_BLOCK_PAGES - 1, page, &spare);
    unsigned long us = usec_timer() - start;

    con_printf("result %x, %lu us\n", result, us);
    if (result & NFC_FAILED)
        return good("no answer");
    con_printf("ECC %08lx\n", (unsigned long)nfc_probe_ecc());
    for (int i = 0; i < 16; i++)
        con_printf("%02x%s", page[i], i % 8 == 7 ? "\n" : " ");
    con_printf("spare");
    for (int i = 0; i < 3; i++)
        con_printf(" %08lx", (unsigned long)spare.word[i]);
    con_printf("\n");
    return good(result ? "damaged or empty" :
                memcmp(page, "W122", 4) ? "not W122" : NULL);
}

static const struct { const char *name; bool (*run)(void); } steps[STEPS] =
{
    { "look at the settings", look },
    { "lock chip 0", lock },
    { "ID of chip 0", id },
    { "read the signature", signature },
};

static int choose(void)
{
    int step = 1;

    con_printf("Up, down: choose a step. Middle: do it.\n"
               "Power: none. Take the next one only\n"
               "if the one before has PASSED.\n\n");
    while (1)
    {
        con_status(CON_LINES - 1, "Step %d: %s", step, steps[step - 1].name);
        switch (stage_wait_button(TIMEOUT_BLOCK))
        {
            case BUTTON_UP:     step = MAX(step - 1, 1); break;
            case BUTTON_DOWN:   step = MIN(step + 1, STEPS); break;
            case BUTTON_SELECT: return step;
            case BUTTON_POWER:  return 0;
        }
    }
}

int stage_flash(void)
{
    if (!safe_to_go())
        return -1;
    int last = choose();
    if (!last)
    {
        con_printf("Nothing done\n");
        return -1;
    }
    con_clear();
    /* That may have taken a while */
    if (!safe_to_go())
        return -1;

    for (int i = 0; i < last; i++)
    {
        con_printf("\nStep %d of %d: %s\n", i + 1, last, steps[i].name);
        wdt_feed();
        if (!steps[i].run())
            return -1 - i;
        con_printf("ok\n");
    }
    return 0;
}

#endif /* YPR0N_FLASH_PROBE */
