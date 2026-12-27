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
#include "config.h"
#include "guarded_writes.h"
#include "system.h"
#include "kernel.h"
#include "i2c-imx37.h"
#include "power.h"
#include "ascodec.h"
#include "ascodec-target.h"
#include "gpio-imx37.h"
#include "marker-ypr0n.h"
#include "ramlog.h"
#include "sleep-imx37.h"
#include "usb.h"
#include "blackbox-ypr0n.h"
#ifdef HAVE_NAND_PRESENT
#include "nand.h"
#endif
#ifndef BOOTLOADER
#include "button.h"
#include "pcm-ypr0n.h"
#include "radio-ypr0n.h"
#endif

void power_init(void)
{
    ascodec_init();
#ifndef BOOTLOADER
    battery_watch_init();
    radio_ypr0n_init();
#endif
}

/* As Linux's mxc_system_off (kernel 0xc00273f0) */
void power_off(void)
{
    static int tries;
    unsigned long cpsr;

    asm volatile ("mrs %0, cpsr" : "=r"(cpsr));
    /* Those that call this from an interrupt do so again and again, so let a
     * transfer end first. See i2c_busy() */
    if ((cpsr & 0x1f) != 0x1f && i2c_busy() && tries++ < 10)
        return;

    ramlog_puts("power off");
    /* button.c's last resort, when Power is held for very long, comes from an
     * interrupt. There is no I2C there, so restart: MBoot then switches off. */
    if ((cpsr & 0x1f) != 0x1f)
    {
        ramlog_puts("forced off");  /* see crash_look() */
        box_end(BOX_FORCED_OFF);
        marker_set_step(STEP_LINUX);
        system_reboot();
    }
#ifdef YPR0N_IDLE_WFI_SAFE
    imx37_idle_allow(false);    /* the power going must not look like a freeze */
#endif
    set_cpu_frequency(0);
    box_text("off: card");
#ifdef HAVE_GUARDED_WRITES
    sdguard_finish();
#endif
#ifdef HAVE_NAND_PRESENT
    nand_hold(true);            /* never let go: no read is under way, none starts */
#endif
#if defined(YPR0N_USB_HW) && !defined(BOOTLOADER)
    usb_ypr0n_disconnect();
#endif
#ifndef BOOTLOADER
    box_text("off: sound");
    audio_ypr0n_close();        /* mutes first, so that nothing pops */
#endif
    marker_clear();             /* somebody wants it off, nothing failed */
#ifndef BOOTLOADER
    charger_close();
#endif
    pmu_write(0x1b, 1, 0x00);   /* backlight */
    gpio_mute(true);
#ifndef BOOTLOADER
    /* Power can still be held (Power and Back make this switch-off): the chip
     * may start again at once. Wait until it is up, at most 3 s: a Power held
     * very long is button.c's last resort from an interrupt, which is above. */
    for (long end = current_tick + 3*HZ;
         (button_read_device() & BUTTON_POWER) && TIME_BEFORE(current_tick, end); )
        sleep(HZ/20);
#endif
    box_text("off: now");
    pmu_write(0x20, 0, 0x03);
    box_end(BOX_OFF);           /* the power is there for half a second more */

    /* Still here: a restart is the next best, to LightROM */
    udelay(1000000);
    marker_set_step(STEP_LINUX);
    system_reboot();
}
