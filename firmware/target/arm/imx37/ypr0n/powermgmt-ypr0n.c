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
#include "system.h"
#include "adc.h"
#include "ascodec.h"
#include "ascodec-target.h"
#include "power.h"
#include "powermgmt.h"
#include "ata_idle_notify.h"
#include "guarded_writes.h"
#ifndef BOOTLOADER
#include "audio.h"
#include "backlight.h"
#include "button.h"
#include "fmradio.h"
#include "font.h"
#include "gpio-imx37.h"
#include "kernel.h"
#include "lcd.h"
#include "marker-ypr0n.h"
#include "ramlog.h"
#include "usb.h"
#endif

/* Voltages as in the build for Linux, powermgmt-ypr0.c */
unsigned short battery_level_disksafe = 3470;

/* the OF shuts down at this voltage */
unsigned short battery_level_shutoff = 3450;

/* voltages (millivolt) of 0%, 10%, ... 100% when charging disabled */
unsigned short percent_to_volt_discharge[11] =
{
    3450, 3502, 3550, 3587, 3623, 3669, 3742, 3836, 3926, 4026, 4200
};

/* voltages (millivolt) of 0%, 10%, ... 100% when charging enabled */
unsigned short percent_to_volt_charge[11] =
{
    3450, 3670, 3721, 3751, 3782, 3821, 3876, 3941, 4034, 4125, 4200
};

#ifndef BOOTLOADER
/** Without the battery's voltage nothing switches off in time. So a bus error
 ** may last a while, but not longer than this since the last measurement that
 ** really succeeded. **/
#define BATTERY_LOST    (HZ * 60)

static volatile long last_measured; /* tick */
/* Since when it is tried without success. When nobody tries, e.g. because a
 * plugin computes without a pause, that isn't the chip's fault. The watchdog
 * ends that after 127 s, this does after twice the time just in case. */
static volatile bool measuring;
static volatile long measuring_since;

/* Millivolts, or < 0. adc_read() can't be used: it doesn't tell errors, and one
 * in the first byte even looks like a good voltage. */
static int battery_measure(void)
{
    /* The chip says when a measurement is done, in a bit that reading clears
     * (Rockbox's other AS3543 players). Whether it does so here, where its
     * interrupt is off, only shows on the player: if the first five all have
     * it, then a measurement without it has not taken place, and the value is
     * an old one. */
    enum { TRIES = 5 };
    static int tries, seen;
    bool learning = tries < TRIES;
    bool flag = learning || seen == TRIES;
    int irq = 0, high, low;

    ascodec_lock();
    if (flag)
        irq = pmu_read(AS3514_IRQ_ENRD2, 0);    /* clears an old one */
    int rc = irq < 0 ? irq : pmu_write(AS3514_ADC_0, 0, ADC_BATTERY << 4);
    irq = 0;
    if (rc >= 0)
    {
        /* Well under a millisecond, usually */
        for (int i = 0; i < 6 && !(irq & IRQ_ADC) && irq >= 0; i++)
        {
            ascodec_wait_adc_finished();
            if (!flag)
                break;
            irq = pmu_read(AS3514_IRQ_ENRD2, 0);
        }
    }
    high = pmu_read(AS3514_ADC_0, 0);
    low = pmu_read(AS3514_ADC_1, 0);
    ascodec_unlock();

    if (rc < 0 || irq < 0 || high < 0 || low < 0)
        return -1;

    if (learning)
    {
        seen += irq & IRQ_ADC;
        if (++tries == TRIES)
            ramlog_printf("battery: done flag in %d of %d", seen, TRIES);
    }
    else if (flag && !(irq & IRQ_ADC))
        return -1;

    int mv = ((high & 3) << 8 | low) * ADC_BATTERY_MV;
    return mv > 2500 && mv < 5000 ? mv : -1;
}

/* In the timer's interrupt: whatever runs or hangs, a plugin too, can't keep
 * it from coming here */
static void battery_tick(void)
{
    static bool good;

    wdt_tick();

    /* Half a minute with the battery measured: this start did not fail */
    if (!good && TIME_AFTER(current_tick, HZ * 30) && last_measured > HZ)
    {
        marker_clear();
        good = true;
    }

    long age = measuring ? current_tick - measuring_since :
                           current_tick - last_measured - BATTERY_LOST;

    /* So that the message can be seen */
    if (age == BATTERY_LOST - HZ * 2)
        backlight_on();
#ifdef HAVE_GUARDED_WRITES
    static bool held;

    if (age == BATTERY_LOST - HZ * 3)
        storage_idle_soon();
    if (age < BATTERY_LOST && held)
    {
        sdguard_hold(false);            /* it was measured after all */
        held = false;
    }
#endif
    if (age < BATTERY_LOST)
        return;
#ifdef HAVE_GUARDED_WRITES
    /* a write which is under way gets some time */
    held = true;
    if (sdguard_hold(true) && age < BATTERY_LOST + HZ * 5)
        return;
#endif

    disable_interrupt(IRQ_FIQ_STATUS);
    gpio_mute(true);
    gpio_radio_off();
    ramlog_puts("battery: no measurement for 60 s, restart");
    wdt_log_hang(); /* more often a thread that hangs than the battery */

    lcd_set_viewport(NULL);
    lcd_set_backdrop(NULL);
    lcd_set_drawinfo(DRMODE_SOLID, LCD_WHITE, LCD_BLACK);
    lcd_setfont(FONT_SYSFIXED);
    lcd_clear_display();
    lcd_puts(0, 1, "The battery can't be measured");
    lcd_puts(0, 2, "any more, so Rockbox stops.");
    lcd_puts(0, 4, "Restarting in 10 seconds");
    lcd_update();

    for (int i = 0; i < 100; i++)
        udelay(100000);
    system_reboot();
}

/* If the buttons don't work, nobody can switch off. So after a minute without
 * sound, and without one press since the start, this does. A press is: up,
 * down, up again, each for 50 ms. That leaves out a button that is stuck and
 * most of what a floating pin does. */
static void no_press_tick(void)
{
    static struct { unsigned char down, ticks, step; } keys[9];
    static bool pressed;
    static long quiet;          /* ticks without sound */

    if (pressed)
        return;

    int now = button_read_device();
    for (unsigned int i = 0; i < ARRAYLEN(keys); i++)
    {
        if (keys[i].down != (now >> i & 1))
        {
            keys[i].down ^= 1;
            keys[i].ticks = 0;
        }
        else if (++keys[i].ticks == HZ/20 &&
                 keys[i].down == (keys[i].step & 1) && ++keys[i].step == 3)
        {
            ramlog_printf("button %x pressed, stays on", 1 << i);
            pressed = true;
#ifdef HAVE_GUARDED_WRITES
            if (quiet >= HZ * 180)
                sdguard_hold(false);    /* held below, but it stays on */
#endif
            return;
        }
    }
    /* Music can go on by itself after a start, and so can the database */
    if (audio_status() == AUDIO_STATUS_PLAY ||
#ifdef YPR0N_USB_HW
        usb_inserted() ||   /* a PC, not a charger */
#endif
#ifdef HAVE_GUARDED_WRITES
        tagcache_gets_on() ||
#endif
        (get_radio_status() & FMRADIO_PLAYING))
    {
#ifdef HAVE_GUARDED_WRITES
        if (quiet >= HZ * 180)
            sdguard_hold(false);
#endif
        quiet = 0;
        return;
    }
    if (++quiet < HZ * 60)
        return;

    if (quiet >= HZ * 180)
    {
#ifdef HAVE_GUARDED_WRITES
        /* a write which is under way gets some time, as in battery_tick() */
        if (sdguard_hold(true) && quiet < HZ * 185)
            return;
#endif
        power_off();        /* from an interrupt: restarts to LightROM */
    }
    /* Again, because a busy database cancels it */
    if (quiet % (HZ * 10) == 0)
    {
        ramlog_puts("no button pressed, switching off");
        sys_poweroff();
    }
}

void battery_watch_init(void)
{
    last_measured = current_tick;
    tick_add_task(battery_tick);
    tick_add_task(no_press_tick);
}

int _battery_voltage(void)
{
    static int last = 3700;

    if (!measuring)
    {
        measuring_since = current_tick;
        measuring = true;
    }
    int mv = battery_measure();

    if (mv >= 0)
    {
        last = mv;
        last_measured = current_tick;
        measuring = false;
    }
    return last;
}

/* While asleep, so without a load: three times, one good one is enough. The
 * limit is the one below which nothing is saved any more. */
enum sleep_battery battery_in_sleep(void)
{
    enum sleep_battery result = SLEEP_BATTERY_LOST;

    for (int i = 0; i < 3; i++)
    {
        int mv = battery_measure();
        if (mv >= battery_level_disksafe)
            return SLEEP_BATTERY_GOOD;
        if (mv >= 0)
            result = SLEEP_BATTERY_LOW;
        udelay(2000);
    }
    return result;
}
#else
/* An error reads as 0, which is not a voltage a running player can have. Then
 * the last good value counts, so that a bus error can't switch off. */
int _battery_voltage(void)
{
    static int last = 3700;
    int mv = adc_read(ADC_BATTERY) * ADC_BATTERY_MV;

    if (mv > 2500 && mv < 5000)
        last = mv;
    return last;
}
#endif

/* The charger is only looked at here: it goes on as Linux left it, or as
 * ascodec_init() set it, and is safe by itself (the chip regulates). */
static bool charging;

unsigned int power_input_status(void)
{
    static int last_connected = -1;
    int status = ascodec_read(AS3514_IRQ_ENRD0);

    if (status < 0)
        return POWER_INPUT_NONE;

    int connected = !!(status & CHG_STATUS);
    charging = connected && !(status & CHG_ENDOFCH);

    if (connected != last_connected)
    {
#ifndef BOOTLOADER
        if (last_connected >= 0)
            reset_battery_filter(_battery_voltage());
#endif
        last_connected = connected;
    }

    return connected ? POWER_INPUT_MAIN_CHARGER : POWER_INPUT_NONE;
}

bool charging_state(void)
{
    return charging;
}
