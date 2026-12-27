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
#include <string.h>
#include <fcntl.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "file_internal.h"
#include "disk.h"
#include "storage.h"
#include "sd-target.h"
#include "crc32.h"
#include "adc.h"
#include "button.h"
#include "ascodec.h"
#include "ascodec-target.h"
#include "imx37.h"
#include "gpio-imx37.h"
#include "loader-info.h"
#include "cold-ypr0n.h"
#include "marker-ypr0n.h"
#include "native-start.h"
#include "ramlog.h"
#ifdef YPR0N_USB_HW
#include "usb.h"
#endif

/* The checks are those of nativeboot.c, which does the same from Linux */
#define ROCKBOX_FILE    "/.rocknative/rockbox.r0n"
#define IMAGE_TARGET    0x40008000
#define MIN_BATTERY     3623    /* mV, 40% in powermgmt-ypr0n.c */
#define CHIP_VERSION    0x61    /* register 0x20 on this player */
#define EXT_POWER_BITS  0x28    /* charger and USB in register 0x25 */
#define WATCHDOG_S      60
#define READ_SIZE       0x10000

static const char *check_power(void)
{
    int chip = pmu_read(AS3514_IRQ_ENRD0, 0);

    if (chip < 0)
        return "Can't tell whether\na cable is in.";
    if (gpio_read(1, 26) || (chip & EXT_POWER_BITS))
        return "Unplug the cable\nfirst.";
    return NULL;
}

/* All up for half a second: Rockbox would take them for its own. After 5 s
 * only Power still counts: another one may be stuck. */
static bool wait_released(void)
{
    for (int i = 0, up = 0; i < 100; i++)
    {
        wdt_feed();
        up = button_read_device() == BUTTON_NONE ? up + 1 : 0;
        if (up == 10)
            return true;
        sleep(HZ / 20);
    }
    return !(button_read_device() & BUTTON_POWER);
}

/* The whole file, header, size and checksum. *image_size is without the 8
 * bytes at the end. */
/* The file system and the card, once: the start menu's USB Drive needs the
 * card too, and a second storage_init() panics. */
void native_storage_start(void)
{
    static bool started;

    if (!started)
    {
        filesystem_init();
        storage_init();
        started = true;
        sleep(HZ / 10);
    }
}

static const char *load(uint8_t *buf, size_t *image_size)
{
    native_storage_start();
    if (!sd_ypr0n_inserted())
        return "No SD card in the\nplayer.";
    wdt_feed();
    if (disk_mount_all() <= 0)
        return "The SD card can't\nbe read.";
    wdt_feed();

    int fd = open(ROCKBOX_FILE, O_RDONLY);
    if (fd < 0)
        return "Not on the SD card:\n.rocknative/\n  rockbox.r0n";

    off_t size = ffilesize(fd);
    if (size < 32 + 8 || size > LOAD_MAX)
    {
        close(fd);
        return "rockbox.r0n has a\nwrong size.";
    }
    size_t len = 0;
    while (len < (size_t)size)
    {
        wdt_feed();
        ssize_t n = read(fd, buf + len, MIN((size_t)size - len, READ_SIZE));
        if (n <= 0)
            break;
        len += n;
    }
    close(fd);
    if (len != (size_t)size)
        return "rockbox.r0n can't\nbe read completely.";

    uint32_t head[5], tail[2];
    len -= sizeof (tail);
    memcpy(head, buf + IMAGE_MAGIC_OFFSET, sizeof (head));
    memcpy(tail, buf + len, sizeof (tail));
    if (head[0] != IMAGE_MAGIC || head[1] != IMAGE_TARGET ||
        head[3] != IMAGE_KIND_ROCKBOX)
        return "rockbox.r0n is not\nRockbox for this\nplayer.";
    if (head[4] != LOADER_INFO_VERSION)
        return "rockbox.r0n is for\nanother version.";
    if (head[2] != len)
        return "rockbox.r0n has a\nwrong size.";
    wdt_feed();
    if (tail[0] != IMAGE_TRAILER_MAGIC || tail[1] != ~crc_32r(buf, len, ~0u))
        return "rockbox.r0n is\ndamaged.\n\nCopy it to the\ncard again.";

    *image_size = len;
    return NULL;
}

static const char *prepare(uint8_t *buf, size_t *image_size,
                           struct loader_info *info)
{
    if (!pmu_identified() || pmu_read(AS3514_SYSTEM, 0) != CHIP_VERSION ||
        pmu_read(AS3514_SYSTEM, 0) != CHIP_VERSION)
        return "The power chip is\nnot recognised.";

    const char *bad = check_power();
    if (bad)
        return bad;

    int mv = adc_read(ADC_BATTERY) * ADC_BATTERY_MV;
    if (mv < 3000 || mv > 4400)
        return "The battery can't\nbe measured.";
    if (mv < MIN_BATTERY)
        return "The battery is too\nlow. Charge it\nfirst.";

    bad = load(buf, image_size);
    if (bad)
        return bad;
    if (!wait_released())
        return "Let go of Power\nfirst.";
    bad = check_power();                /* that took a while */
    if (bad)
        return bad;

    /* No LOADER_FLAG_FB: the menu has the panel in its own mode, Linux's
     * picture is not shown any more */
    memset(info, 0, sizeof (*info));
    info->magic = LOADER_INFO_MAGIC;
    info->version = LOADER_INFO_VERSION;
    info->stage = STAGE_ROCKBOX;
    info->battery_mv = mv;
    info->flags = LOADER_FLAG_WDT;
    info->pmu_version = LOADER_PMU_KNOWN | CHIP_VERSION;
    return NULL;
}

const char *native_start(void)
{
    uint8_t *image = (uint8_t *)LOAD_BASE;
    size_t image_size = 0;
    struct loader_info info;
    struct start_marker before;

    /* Reading a card can hang too */
    bool marked = marker_get(&before);
    marker_set_step(STEP_LOADING);

    const char *bad = prepare(image, &image_size, &info);
    if (bad)
    {
        ramlog_printf("native start: refused: %s", bad);
        if (marked)
            marker_set_step(before.step);
        else
            marker_clear();
        return bad;
    }
    ramlog_printf("native start: %lu bytes, %u mV", (unsigned long)image_size,
                  (unsigned int)info.battery_mv);

    marker_set_step(STEP_ROCKBOX);
    if (loader_info_get())              /* only our loader leaves that */
    {
        cold_log();
        cold_put_back();
    }
    wdt_arm(WATCHDOG_S);                /* from here on a hang is a reset */
#ifdef YPR0N_USB_HW
    /* The menu stopped USB for good; if it is on anyway, stop it now */
    if (!usb_ypr0n_is_off())
    {
        ramlog_puts("usb: on at the jump, stopped");
        usb_enable(false);
    }
#endif
    disable_interrupt(IRQ_FIQ_STATUS);
    native_jump(image, image_size, &info);
}
