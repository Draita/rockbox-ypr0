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

#define PLL3_CTL        REG32(PLL3_BASE_ADDR)
#define PLL_ON          (1 << 5)
#define PLL_LOCKED      (1 << 0)
#define CCM_CSCMR1      REG32(CCM_BASE_ADDR + 0x34)
#define PHY_FROM_PLL3   (1 << 26)   /* 0: from the 24 MHz crystal */

#define USB_REG(o)      REG32(OTG_BASE_ADDR + (o))
#define USB_ID          USB_REG(0x000)
#define USB_DCCPARAMS   USB_REG(0x124)
#define DCC_DEVICE      (1 << 7)
#define DCC_ENDPOINTS   0x1f

/** Clocks **/

/*
 * The one exception to "nobody writes to a PLL". The core's first clock,
 * CG_USB, comes from PLL3, which is off when Rockbox starts. Samsung's kernel
 * has it on for the first 0.1 s of USB, and also around each access to the
 * card, hundreds of times per start (0xc0023f90, 0xc0155324).
 *
 * Only bit 5 changes, the frequency stays as MBoot set it. If it is on already,
 * then somebody uses it: it is left alone, also afterwards. If it is off,
 * nothing can be running from it: sd-ypr0n.c has then chosen PLL2 for the card,
 * and the CPU, the buses, the sound and the screen have other sources.
 */
static bool pll3_run(bool on)
{
    static bool ours;

    if (!on)
    {
        if (ours)
            PLL3_CTL &= ~PLL_ON;
        ours = false;
        return true;
    }

    if (!(PLL3_CTL & PLL_ON))
    {
        ours = true;
        PLL3_CTL |= PLL_ON;
    }

    /* Samsung waits without a limit. 0.1 ms is usual for such a PLL. */
    for (int i = 0; i < 1000; i++)
    {
        if (PLL3_CTL & PLL_LOCKED)
            return true;
        udelay(10);
    }

    pll3_run(false);
    return false;
}

/* CG_USB is only needed at the start. After that the core has its clock from
 * the PHY. */
static const uint8_t gates[] = { CG_USB, CG_USB_PHY, CG_TMAX1, CG_USB_AHB };

static const char *clocks_on(void)
{
    /* MBoot leaves the PHY on PLL3, Linux puts it on the crystal. Not started
     * from Linux: no USB. */
    if (CCM_CSCMR1 & PHY_FROM_PLL3)
        return "PHY on PLL3";
    if (!pll3_run(true))
        return "PLL3 does not lock";
    for (unsigned int i = 0; i < ARRAYLEN(gates); i++)
        ccm_gate(gates[i], true);
    return NULL;
}

#ifndef BOOTLOADER

#include "guarded_writes.h"
#include "i2c-imx37.h"
#include "storage.h"
#include "usb.h"
#include "usb_core.h"
#include "usb_drv.h"

#define USB_CMD         USB_REG(0x140)
#define CMD_RUN         (1 << 0)
#define CMD_RESET       (1 << 1)
#define USB_INTR        USB_REG(0x148)
#define USB_STS         USB_REG(0x144)
#define STS_RESET       (1 << 6)
#define USB_PORTSC      USB_REG(0x184)
#define PORTSC_PHY_SLEEP (1 << 23)

/* running: clocks are on, the core may be touched */
static volatile bool running, failed, host_seen, ejected, announced;
static volatile long running_since, ejected_at;

static bool cmd_clears(uint32_t bit)
{
    for (int i = 0; i < 10000; i++)
    {
        if (!(USB_CMD & bit))
            return true;
        udelay(1);
    }
    return false;
}

static const char *core_stop_and_reset(void)
{
    USB_CMD &= ~CMD_RUN;
    if (!cmd_clears(CMD_RUN))
        return "does not stop";
    USB_CMD |= CMD_RESET;
    if (!cmd_clears(CMD_RESET))
        return "does not reset";
    return NULL;
}

/* usbotg_init, up to its msleep(100) */
static const char *phy_start(void)
{
    const char *why;

    USB_PORTSC &= ~PORTSC_PHY_SLEEP;
    if ((why = core_stop_and_reset()))
        return why;
    USB_REG(0x600) &= ~0x00000800;
    USB_REG(0x600) &= ~0x00000008;
    USB_REG(0x600) |= 0x00002000;
    USB_REG(0x600) &= ~0x01000000;
    USB_PORTSC &= ~0xc0000000;          /* the PHY is UTMI */
    USB_REG(0x60c) &= ~0x00180000;
    USB_REG(0x60c) = USB_REG(0x60c);    /* so it does */
    if ((why = core_stop_and_reset()))
        return why;
    sleep(HZ/10);
    return NULL;
}

static void core_off(void)
{
    USB_PORTSC |= PORTSC_PHY_SLEEP;
    for (int i = ARRAYLEN(gates) - 1; i > 0; i--)
        ccm_gate(gates[i], false);
}

static const char *core_on(void)
{
    const char *why = clocks_on();
    if (why)
        return why;

    why = phy_start();
    ccm_gate(CG_USB, false);
    pll3_run(false);

    if (!why)
    {
        USB_REG(0x608) &= ~0x00800000;
        USB_REG(0x608) &= ~0x01000000;
        USB_PORTSC |= PORTSC_PHY_SLEEP;
        USB_PORTSC &= ~PORTSC_PHY_SLEEP;

        uint32_t params = USB_DCCPARAMS;
        ramlog_printf("usb: core %lx, %lx", (unsigned long)USB_ID,
                      (unsigned long)params);
        if (!(params & DCC_DEVICE) ||
            (params & DCC_ENDPOINTS) < USB_NUM_ENDPOINTS)
            why = "not the expected core";
    }
    if (why)
        core_off();
    return why;
}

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
        const char *why = core_on();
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
        core_off();
        ramlog_puts("usb: off");
    }
}

void usb_attach(void)
{
    /* usb_enable() has done it: only a PC that asks something brings us here */
}

/** The card **/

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
    ramlog_printf("usb: card back, %s", mounted ? "mounted" : "no volume");
#ifdef HAVE_GUARDED_WRITES
    sdguard_take_back(mounted);
#endif
}

/* The same condition as for Rockbox's own writes: /.rocknative/allow-writes
 * was there, and the card is the one that was checked then */
bool sd_readonly(IF_MD_NONVOID(int drive))
{
    IF_MD((void)drive;)
#ifdef HAVE_GUARDED_WRITES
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
                announce(true);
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
    }
}

void usb_init_device(void)
{
    static long stack[2*DEFAULT_STACK_SIZE / sizeof(long)];

    usb_drv_startup();
    create_thread(cable_thread, stack, sizeof(stack), 0, "cable"
                  IF_PRIO(, PRIORITY_SYSTEM) IF_COP(, CPU));
}

#else /* BOOTLOADER */

/** Test program: does the USB block answer? **/

#include "console-ypr0n.h"
#include "ypr0n-stages.h"

/* Nothing is written to the block itself, so the PHY keeps sleeping and a PC
 * sees nothing. Each line is in the RAM log before the step it is about: after
 * a hang the last one tells where. */
int stage_usb(void)
{
    static const uint16_t regs[] =
        { 0x000, 0x124, 0x600, 0x604, 0x608, 0x60c };
    const uint32_t pll = PLL3_CTL;
    uint32_t was[6];
    int bad = 0;

    con_printf("Cable %s\n", gpio_read(1, 26) ? "in" : "out");
    con_printf("PLL3 %08lx CSCMR1 %08lx\n", (unsigned long)pll,
               (unsigned long)CCM_CSCMR1);
    for (int i = 0; i < 6; i++)
    {
        was[i] = REG32(CCM_BASE_ADDR + 0x88 + 4 * i);
        con_printf("CCGR%d %08lx\n", i, (unsigned long)was[i]);
    }

    con_printf("Clocks on...\n");
    const char *why = clocks_on();
    if (why)
    {
        con_printf("BAD: %s\n", why);
        return -1;
    }
    con_printf("PLL3 %08lx\n", (unsigned long)PLL3_CTL);

    for (unsigned int i = 0; i < ARRAYLEN(regs); i++)
    {
        con_printf("+%03x ", regs[i]);
        con_printf("%08lx\n", (unsigned long)USB_REG(regs[i]));
    }
    uint32_t params = USB_DCCPARAMS;

    con_printf("Clocks off...\n");
    for (int i = ARRAYLEN(gates) - 1; i >= 0; i--)
        ccm_gate(gates[i], false);
    pll3_run(false);

    for (int i = 0; i < 6; i++)
        bad += was[i] != REG32(CCM_BASE_ADDR + 0x88 + 4 * i);
    /* the lock may take a moment to go */
    bad += (pll ^ PLL3_CTL) & ~PLL_LOCKED ? 1 : 0;
    con_printf("%s: all as it was\n", bad ? "BAD" : "ok");

    if (!(params & DCC_DEVICE) || (params & DCC_ENDPOINTS) < USB_NUM_ENDPOINTS)
    {
        con_printf("BAD: not the expected core\n");
        bad++;
    }
    return -bad;
}

#endif /* BOOTLOADER */
#endif /* YPR0N_USB_HW */
