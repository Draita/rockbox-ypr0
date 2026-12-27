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
 * USB: the card as a drive for a PC. Only in a build with -DYPR0N_USB, see
 * docs/YPR0-NATIVE.md. This file is about the cable, the clocks and the PHY;
 * the core itself is usb-drv-arc.c, and the card goes to the PC and back in
 * sd-guard.c.
 *
 * The registers are written in the order that was recorded from Samsung's
 * kernel (usbotg_init_ext, 0xc0028984, and usbotg_init, 0xc003494c). There is
 * no manual: what the bits of +0x600 to +0x60c do is not known.
 *
 * Nothing here writes to the power chip, to the cable detector or to a pad.
 * Whatever goes wrong ends in usb_drv_failed(): all goes back as it was found,
 * and USB stays off until the cable is plugged in again.
 */

#include "config.h"

#ifdef YPR0N_USB_HW

#include "system.h"
#include "kernel.h"
#include "thread.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"
#include "ramlog.h"
#include "tzic-imx37.h"

#include "usb-phy-imx37.h"
#include "usb-phy-imx37-internal.h"

#ifndef BOOTLOADER

#include <stdio.h>
#include <string.h>
#include "file.h"
#include "guarded_writes.h"
#include "i2c-imx37.h"
#include "storage.h"
#include "usb.h"
#include "usb_core.h"
#include "usb_drv.h"
#ifdef HAVE_NAND_PRESENT
#include "nand.h"
#endif
#ifdef USB_STORAGE_FLASH_LUN
#include "flash-ypr0n.h"
#endif

/* running: clocks are on, the core may be touched */
static volatile bool running, failed, host_seen, ejected, announced;
static volatile long running_since, ejected_at;


/** For the USB stack **/

void usb_drv_failed(const char *why)
{
    if (failed)
        return;
    failed = true;
    /* or it could go on interrupting. The thread below does the rest. */
    tzic_disable_int(INT_USB_OTG);
    ramlog_printf("usb: failed, %s", why);
}

void usb_ejected_by_host(void)
{
    ejected_at = current_tick;
    ejected = true;
}

static void usb_interrupt(void)
{
    if (USB_STS & STS_RESET)
        host_seen = true;
    usb_drv_int();
}

void usb_drv_int_enable(bool enable)
{
    if (enable)
        tzic_enable_int(INT_USB_OTG, INT_PRIO_DEFAULT, usb_interrupt);
    else
        tzic_disable_int(INT_USB_OTG);
}

bool usb_ypr0n_host(void)
{
    return running && host_seen;
}

void usb_ypr0n_disconnect(void)
{
    if (!running)
        return;
    USB_INTR = 0;
    USB_CMD &= ~CMD_RUN;
}

/* From the USB thread */
void usb_enable(bool on)
{
    if (on == running)
        return;

    if (on)
    {
        failed = host_seen = ejected = false;
        const char *why = usb_phy_core_on();
        if (why)
        {
            usb_drv_failed(why);
            return;
        }
        running_since = current_tick;
        running = true;
        usb_core_init();
    }
    else
    {
        /* First, as the card is mounted and checked in usb_core_exit() */
        tzic_disable_int(INT_USB_OTG);
        usb_ypr0n_disconnect();
        usb_core_exit();
        running = false;
        usb_phy_core_off();
        ramlog_puts("usb: off");
    }
}

void usb_attach(void)
{
    /* usb_enable() has done it: only a PC that asks something brings us here */
}

/** The clocks as they were found, to compare with the emulator **/

static char clocks[100];

/* Before anything here changes them; the start menu did already */
void usb_ypr0n_look(void)
{
    snprintf(clocks, sizeof(clocks), "CSCMR1 %08lx CDCDR %08lx PLL3 %08lx "
             "CCGR %08lx %08lx %08lx\n",
             (unsigned long)CCM_CSCMR1, (unsigned long)CCM_CDCDR,
             (unsigned long)PLL3_CTL, (unsigned long)CCM_CCGR0,
             (unsigned long)CCM_CCGR1, (unsigned long)CCM_CCGR2);
}

/* Each different line once. Only a few are possible, but it has a limit. */
void usb_ypr0n_save_clocks(void)
{
#ifdef HAVE_GUARDED_WRITES
    static const char name[] = ROCKBOX_DIR "/usb-clocks.txt";
    char old[1000];
    int len = 0;

    static bool logged;
    if (!logged)
        ramlog_printf("usb: %s", clocks);
    logged = true;
#ifndef YPR0N_BACKGROUND_CHECK
    if (!sdguard_on())
        return;
#endif

    int fd = open(name, O_RDONLY);
    if (fd >= 0)
    {
        len = read(fd, old, sizeof(old) - 1);
        close(fd);
        if (len < 0)
            return;
    }
    old[len] = 0;
    if (strstr(old, clocks) || len + sizeof(clocks) > sizeof(old))
        return;
#ifdef YPR0N_BACKGROUND_CHECK
    /* only now: reading does not wait for the check of the card. Nor does
     * this: it is called again when the check is over (main.c) */
    if (!sdguard_on_nowait())
        return;
#endif

    fd = open(name, O_WRONLY|O_CREAT|O_APPEND, 0666);
    if (fd >= 0)
    {
        write(fd, clocks, strlen(clocks));
        close(fd);
    }
#endif
}

/** The card **/

#ifdef HAVE_GUARDED_WRITES
#define SPEED_FILE      ROCKBOX_DIR "/usb-speed.txt"
#define SPEED_MAX       (16*1024)   /* then it starts again */
int usb_storage_speed_take(char *buf, int size);

/* Only if the check of the card after the PC is good: sdguard_on() says so, and
 * is false after a pulled card or a card the PC changed */
void usb_ypr0n_save_speed(void)
{
    char text[440];
    int len = usb_storage_speed_take(text, sizeof(text));

    if (len == 0)
        return;
    if (!sdguard_on())
    {
        ramlog_puts("usb: speed not saved, writing is off");
        return;
    }
    int fd = open(SPEED_FILE, O_WRONLY|O_CREAT|O_APPEND, 0666);
    if (fd >= 0 && lseek(fd, 0, SEEK_END) > SPEED_MAX)
    {
        close(fd);
        fd = open(SPEED_FILE, O_WRONLY|O_CREAT|O_TRUNC, 0666);
    }
    if (fd < 0)
    {
        ramlog_puts("usb: speed not saved");
        return;
    }
    bool good = write(fd, text, len) == len;
    good = close(fd) == 0 && good;
    ramlog_puts(good ? "usb: speed saved" : "usb: speed not saved");
}
#else
void usb_ypr0n_save_speed(void)
{
}
#endif

void usb_card_lend(void)
{
#ifdef HAVE_GUARDED_WRITES
    sdguard_lend();
#endif
    ramlog_printf("usb: the PC has the card, %s",
                  sd_readonly(IF_MD(0)) ? "read only" : "writable");
}

void usb_card_back(bool mounted)
{
#ifdef HAVE_DRIVE_VOLUME_RANGES
    mounted = volume_drive(0) >= 0;     /* not: the other drive is mounted */
#endif
    ramlog_printf("usb: card back, %s", mounted ? "mounted" : "no volume");
#ifdef HAVE_GUARDED_WRITES
    sdguard_take_back(mounted);
    if (mounted)
        usb_ypr0n_save_speed();
#endif
}

/* The same condition as for Rockbox's own writes: /.rocknative/allow-writes
 * was there, and the card is the one that was checked then. Never with
 * YPR0N_USB_READONLY, while Rockbox itself can still save. */
bool sd_readonly(IF_MD_NONVOID(int drive))
{
    IF_MD((void)drive;)
#if defined(HAVE_GUARDED_WRITES) && !defined(YPR0N_USB_READONLY)
    return !sdguard_on();
#else
    return true;
#endif
}

/** The cable **/

#define TYPE_PC         0x04
#define TYPE_CHARGER    0x40

int usb_detect(void)
{
    return announced ? USB_INSERTED : USB_EXTRACTED;
}

static void announce(bool on)
{
    announced = on;
    usb_status_event(on ? USB_INSERTED : USB_EXTRACTED);
}

/* A PC, a charger, or not known: then it is tried for 10 s if a PC is there.
 * Nobody else is told of a charger, so nothing changes. */
static void cable_thread(void)
{
    enum { NOTHING, ASK, USB, DONE } state = NOTHING;
    bool cable = false;
    int changed = 0, type = 0;
    long since = 0;

    while (1)
    {
        sleep(HZ/20);

        changed = gpio_read(1, 26) != cable ? changed + 1 : 0;
        if (changed == 3)
        {
            changed = 0;
            cable = !cable;
            since = current_tick;
            if (!cable && announced)
                announce(false);
            state = cable ? ASK : NOTHING;
            ramlog_printf("usb: cable %s", cable ? "in" : "out");
        }

        if (state == ASK && !running)
        {
            type = i2c_cable_type();
            if (type != TYPE_PC && type != TYPE_CHARGER &&
                TIME_BEFORE(current_tick, since + 2*HZ))
                continue;
            ramlog_printf("usb: cable type %x", type);
            state = type == TYPE_CHARGER ? DONE : USB;
            failed = ejected = false;
            if (state == USB)
            {
#ifdef USB_STORAGE_FLASH_LUN
                /* Before the PC is told of anything: it asks only once how
                 * many drives there are. This has a limit of 5 s, then
                 * the PC gets the card alone. The reason is in the RAM log. */
                flash_ypr0n_open(FLASH_OPEN_USB);
#elif defined(HAVE_NAND_PRESENT)
                /* As above, for the drive Rockbox has too. It stays open. */
                nand_open();
#endif
                announce(true);
            }
        }
        else if (state == USB &&
                 (failed ||
                  (ejected && TIME_AFTER(current_tick, ejected_at + HZ)) ||
                  (running && !host_seen && type != TYPE_PC &&
                   TIME_AFTER(current_tick, running_since + 10*HZ))))
        {
            announce(false);
            state = DONE;       /* until the cable is out */
        }
#ifdef USB_STORAGE_FLASH_LUN
        if (state != USB && !running)
            flash_ypr0n_close();
#endif
    }
}

void usb_init_device(void)
{
    static long stack[2*DEFAULT_STACK_SIZE / sizeof(long)];

    usb_drv_startup();
    create_thread(cable_thread, stack, sizeof(stack), 0, "cable"
                  IF_PRIO(, PRIORITY_SYSTEM) IF_COP(, CPU));
}

#endif /* !BOOTLOADER */
#endif /* YPR0N_USB_HW */
