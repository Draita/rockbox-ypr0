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

/* Sleep instead of power off, for apps/misc.c. The sleep itself is in
 * sleep-imx37.c. There is no internal storage here, so nothing to check when
 * waking up; everything lives in the RAM and on the card. */

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "string.h"
#include "ascodec.h"
#include "ascodec-target.h"
#include "backlight.h"
#include "backlight-target.h"
#include "button.h"
#include "gpio-imx37.h"
#include "guarded_writes.h"
#include "lcd.h"
#include "lcd-target.h"
#include "marker-ypr0n.h"
#include "pcm-ypr0n.h"
#include "pcm_mixer.h"
#include "power.h"
#include "powermgmt.h"
#include "radio-ypr0n.h"
#include "ramlog.h"
#include "sd-target.h"
#include "sleep-imx37.h"
#include "suspend.h"
#include "blackbox-ypr0n.h"
#ifdef HAVE_NAND_PRESENT
#include "crash-ypr0n.h"
#include "nand.h"
#endif

/* Names as in the test program. < 0: no such level */
static int level_by_name(const char *mode)
{
    static const char * const names[] =
    {
        [SLEEP_DOZE] = "doze", [SLEEP_WAIT] = "wait", [SLEEP_STOP] = "stop"
    };

    for (int i = SLEEP_DOZE; i <= SLEEP_STOP; i++)
        if (!strcmp(mode, names[i]))
            return i;
    return -1;
}

/* imx37_sleep() looks at all of this again */
enum suspend_result suspend_check(const char *mode)
{
    int status = pmu_read(AS3514_IRQ_ENRD0, 0);

    /* This comes first of all. A press after the one that asked for the sleep
     * takes it back. */
    button_watch_power();
    if (level_by_name(mode) < 0 || status < 0 || !pmu_identified())
        return SUSPEND_FAILED;
    return (status & CHG_STATUS) || gpio_read(1, 26) ? SUSPEND_EXT_POWER :
                                                       SUSPEND_OK;
}

enum released { RELEASED, STILL_HELD, TAPPED };

/* All buttons up for half a second, then the screen off */
static enum released wait_released(void)
{
    long start = current_tick, end = start + 15*HZ;

    /* The message says to release the button, so it can be read until then, and
     * for a second at least */
    for (int up = 0; up < 10 || TIME_BEFORE(current_tick, start + HZ); )
    {
        wdt_feed();
        sleep(HZ/20);
        up = button_read_device() == BUTTON_NONE ? up + 1 : 0;
        /* the battery or the sleep timer can ask for a real power off */
        if (TIME_AFTER(current_tick, end) || !sys_suspend_pending())
            return STILL_HELD;
        if (button_power_tapped())
            return TAPPED;
    }

    /* Until here each repeat of the button keeps the light on */
    backlight_on_ignore(true, 0);
    /* twice: the backlight thread can still have something in its queue */
    for (int i = 0; i < 2; i++)
    {
        backlight_hw_off();
        sleep(HZ/20);
    }
    /* The light comes on at waking before anything is drawn: not with the
     * message still there */
    memset((void *)FRAME, 0, FRAME_BYTES);
    return RELEASED;
}

/* Asleep this long, the player switches off. All is saved by then. */
#define SLEEP_MOST_SECONDS  (2 * 24 * 60 * 60)

static enum sleep_battery battery;

/* About every 9 minutes, with interrupts off */
static bool check_battery(void)
{
    battery = battery_in_sleep();
    return battery == SLEEP_BATTERY_GOOD;
}

enum suspend_result system_suspend(const char *mode)
{
    enum suspend_result result = SUSPEND_FAILED;
    struct imx37_sleep_info info;

#ifdef YPR0N_BOX
    if (level_by_name(mode) == SLEEP_STOP && !box_on(SW_DEEP_SLEEP))
        mode = "doze";
#endif
    box_text("slp:mixer");
    mixer_reset();

    box_text("slp:buttons up?");
    enum released released = wait_released();
    if (released == TAPPED)
    {
        ramlog_puts("sleep: not begun, Power was pressed");
        button_drop_press();
        result = SUSPEND_OK;
    }
    else if (released == STILL_HELD)
        ramlog_puts("sleep: refused, still held or asked back");
#ifdef HAVE_GUARDED_WRITES
    else if (!sdguard_pause())
    {
        ramlog_puts("sleep: refused, card busy");
        result = SUSPEND_CARD_BUSY;
    }
#endif
    else
    {
        box_text("slp:card off");
        marker_clear();     /* it ran, whatever ends the sleep */
#ifdef HAVE_NAND_PRESENT
        nand_hold(true);    /* no read of the internal storage under way */
#endif
        sd_ypr0n_suspend();
        battery = SLEEP_BATTERY_GOOD;
        cpu_boost(true);    /* sleep is only known from 532 MHz and 1.05 V */
        enum imx37_wake wake = imx37_sleep(level_by_name(mode), true,
                                           SLEEP_MOST_SECONDS, check_battery,
                                           &info);
        cpu_boost(false);
        if (wake == SLEEP_BUTTON_HELD)
            button_drop_press();

        /* The screen and the sound are still off, and stay it */
        if (wake == WAKE_TIME ||
            (wake == WAKE_CHECK && battery == SLEEP_BATTERY_LOW))
        {
            ramlog_printf("sleep: %s, switching off", wake == WAKE_TIME ?
                          "long enough" : "battery low");
            suspend_power_off();
        }

        /* With a check that can't be done it wakes up: from here on the watch
         * in powermgmt-ypr0n.c is there again */
        if (wake == SLEEP_EXTERNAL_POWER)
            result = SUSPEND_EXT_POWER;
        /* A button while the screen was dark already: awake again, no message */
        else if (wake == SLEEP_BUTTON_HELD ||
                 (wake > 0 && (wake != WAKE_UNKNOWN || info.seconds > 0)))
            result = SUSPEND_OK;
        ramlog_puts("resume: card");
        box_text("res:card");
        sd_ypr0n_resume();
#ifdef HAVE_NAND_PRESENT
        nand_hold(false);
#endif
    }

    ramlog_puts("resume: screen");
    box_text("res:screen");
    backlight_hw_on();
    return result;
}

void suspend_power_off(void)
{
#ifdef HAVE_NAND_PRESENT
    internal_forget();
#endif
    power_off();
    while (1);
}

bool system_resume(void)
{
    ramlog_puts("resume: radio");
    box_text("res:radio");
    radio_ypr0n_resume();
    ramlog_puts("resume: sound");
    box_text("res:sound");
    audio_ypr0n_reopen();
    ramlog_puts("resume: done");
    box_text("res:done");
    backlight_on_ignore(false, 0);
    backlight_on();
    return true;
}

bool suspend_card_busy(void)
{
    return sd_ypr0n_resume_busy();
}
