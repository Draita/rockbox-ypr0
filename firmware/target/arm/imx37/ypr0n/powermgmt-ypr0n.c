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
#include "i2c-imx37.h"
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
#include "start-ypr0n.h"
#include "ramlog.h"
#include "usb.h"
#endif
#include "blackbox-ypr0n.h"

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
 ** may last a while: this long since a measurement was started and failed, or,
 ** when nobody measures (a hang, a plugin without a pause), twice this long
 ** since the last one that really succeeded (see age in battery_tick()). **/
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
    if (!good && !start_running() && TIME_AFTER(current_tick, HZ * 30) && last_measured > HZ)
    {
        marker_clear();
        good = true;
    }
#ifdef HAVE_NAND_PRESENT
    /* While the card can still be written: see internal_low_battery() */
    static bool low;
    if (good && (low ? battery_voltage() > battery_level_disksafe + 230 :
                       battery_voltage() < battery_level_disksafe + 80))
    {
        low = !low;
        button_queue_post(SYS_BATTERY_LOW, low);
    }
#endif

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
    if (i2c_busy() && age < BATTERY_LOST + HZ * 6)
        return;

    disable_interrupt(IRQ_FIQ_STATUS);
    /* The wait below is 10 s and wdt_tick() does not run in it: the high
     * voltage first, so a watchdog restart in it finds that one */
    set_cpu_frequency(0);
    gpio_mute(true);
    gpio_radio_off();
    ramlog_puts("battery: no measurement for 60 s, restart");
    box_end(BOX_GAVE_UP);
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
#define NO_PRESS_OFF    (HZ * 60)
#define NO_PRESS_WARN   (HZ * 45)
static bool pressed;
static long quiet;              /* ticks without sound */

/* It is still alive and in use */
static void stays_on(void)
{
    pressed = true;
#ifdef HAVE_GUARDED_WRITES
    if (quiet >= HZ * 180)
        sdguard_hold(false);    /* held below */
#endif
}

int no_press_seconds(void)
{
    long q = quiet;
    return pressed || q < NO_PRESS_WARN || q >= NO_PRESS_OFF ? 0 :
           (NO_PRESS_OFF - q + HZ - 1) / HZ;
}

static void no_press_tick(void)
{
    static struct { unsigned char down, ticks, step; } keys[9];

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
            stays_on();
            return;
        }
    }
#ifdef YPR0N_USB_HW
    /* So does a cable that somebody plugs in, with a PC at the other end. One
     * that was in from the start says nothing. */
    static bool cable_was_out;
    if (!gpio_read(1, 26))
        cable_was_out = true;
    else if (cable_was_out && usb_ypr0n_host())
    {
        ramlog_puts("a PC was connected, stays on");
        stays_on();
        return;
    }
#endif
    /* Music can go on by itself after a start, and so can the database. And
     * while it charges: switching off drops the current to 55 mA */
    if (audio_status() == AUDIO_STATUS_PLAY || charger_is_charging() ||
        start_running() ||  /* it has its own limit */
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
    if (++quiet == NO_PRESS_WARN)
        button_queue_post(SYS_NO_PRESS, 0);
    if (quiet < NO_PRESS_OFF)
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

#ifndef BOOTLOADER
/** The charger: 350 mA with a cable, as Samsung's r0pmu.ko, a PC or a charger.
 ** The chip regulates current and voltage and watches the temperature, but at
 ** the end it only tells: datasheet 1.11, page 40 and register 0x25, "turn off
 ** charger". So this switches it off, and after a time limit too. It goes on
 ** again only after the cable was out. **/

/* Seconds: an empty battery at the lowest current (datasheet: 8% less) while
 * music and screen are on, and half of that again for the slow last part */
#define CHARGE_LIMIT    (BATTERY_CAPACITY_DEFAULT * 3600 / \
                         (CURRENT_MAX_CHG * 92 / 100 - CURRENT_NORMAL - \
                          CURRENT_BACKLIGHT) * 3 / 2)

static enum { CABLE_OUT, CHARGES, STOPPED } charger;

bool charger_is_charging(void)
{
    return charger == CHARGES;
}
static int charger_is = -1;     /* what 0x19.1 has for sure, or -1 */

static void charger_stop(const char *why, long ticks)
{
    ramlog_printf("charger: stop, %s, after %ld s", why, ticks / HZ);
    charger = STOPPED;
}

static bool charger_set(int value)
{
    charger_is = pmu_write(AS3543_CHARGER, 1, value) == 0 ? value : -1;
    return charger_is == value;
}

/* With every look at register 0x25 (value, or an error < 0) */
/* What 0x19.1 says before anything is written. On the player it seems to follow
 * the cable, not what was written. */
static void charger_look(const char *cable)
{
    static int logged;

    if (logged++ < 100)     /* a loose cable */
        ramlog_printf("charger: cable %s, 19.1 reads %x", cable,
                      ascodec_read_charger());
}

static void charger_step(int status)
{
    static long next, last, full_since, out_since, on_at, failed_at;
    static long low_since, volt_next;   /* STOPPED, cable in, battery low */
    static bool restarted;      /* the cable may start charging once again */
    static long used;           /* ticks with 350 mA */
    static int in, out, full;   /* how often in a row */
    static bool was_on, failed;
    long now = current_tick;

    if (!pmu_identified() || pmu_id != 0x61 || TIME_BEFORE(now, next))
        return;
    next = now + HZ/4;          /* before the I2C: others call this too */
    if (charger == CHARGES)
        used += now - last;
    last = now;

    /* After "off" the chip might not tell the cable any more, so for "out" the
     * pin must say so as well: else it would start again by itself */
    bool cable = status >= 0 && (status & CHG_STATUS);
    in = cable ? in + 1 : 0;
    out = status >= 0 && !cable && !gpio_read(1, 26) ? out + 1 : 0;

    if (out >= 2)
    {
        if (charger != CABLE_OUT)
        {
            charger_look("out");
            out_since = now;
        }
        else if (TIME_AFTER(now, out_since + HZ*60))
            used = 0;           /* not after every hiccup of a loose cable */
        charger = CABLE_OUT;
        restarted = false;
        low_since = 0;
    }
    else if (charger == CHARGES)
    {
        if (status < 0)
            charger_stop("status can't be read", used);
        else if (used >= CHARGE_LIMIT * HZ)
            charger_stop("time limit", used);
        else if (!cable || !(status & CHG_ENDOFCH))
            full = 0;
        else if (full++ == 0)
            full_since = now;
        else if (full >= 60 && TIME_AFTER(now, full_since + HZ*60))
            charger_stop("full", used);
    }
    else if (charger == STOPPED && cable && !restarted &&
             used < CHARGE_LIMIT * HZ)
    {
        /* At 0x5d with the cable in the player may run from the battery (not
         * known): when it is below 4.00 V for 5 minutes, once, 0x5c again.
         * The time limit and "full" stop it as before. */
        if (TIME_AFTER(now, volt_next))
        {
            int mv = _battery_voltage();
            volt_next = now + HZ*5;
            if (mv >= 4000)
                low_since = 0;
            else if (!low_since)
                low_since = now;
            else if (TIME_AFTER(now, low_since + HZ*300))
            {
                ramlog_printf("charger: again, %d mV", mv);
                restarted = true;
                charger = CHARGES;
                on_at = now;
                full = 0;
                if (!charger_set(CHARGER_FULL))
                    charger_stop("350 mA not set", used);
            }
        }
    }
    else if (charger == CABLE_OUT && in >= 6 && charger_is == CHARGER_LOW &&
#ifdef YPR0N_BOX
             box_on(SW_CHARGE_350) &&    /* else it goes on with 55 mA */
#endif
             (!was_on || TIME_AFTER(now, on_at + HZ*10)))
    {
        charger_look("in");
        if (used >= CHARGE_LIMIT * HZ)
            charger_stop("time limit", used);
        else
        {
            charger = CHARGES;
            was_on = true;
            on_at = now;
            full = 0;
            if (!charger_set(CHARGER_FULL))
                charger_stop("350 mA not set", used);
        }
    }

    /* Only 350 mA is never tried again. This way it is, but not all the time */
    int value = charger == CHARGES ? CHARGER_FULL :
                charger == STOPPED ? CHARGER_OFF : CHARGER_LOW;
    static int off_tries;
    if (value != CHARGER_OFF)
        off_tries = 0;
    if (value != charger_is && off_tries < 3 &&
        (!failed || TIME_AFTER(now, failed_at + HZ*10)))
    {
        failed = !charger_set(value);
        failed_at = now;
        /* The player's chip still says 0x5c after 0x5d. Whether it has stopped
         * isn't known; more of the same doesn't help. */
        if (failed && value == CHARGER_OFF && ++off_tries == 3)
            ramlog_puts("charger: doesn't say it is off, left like this");
    }
#ifdef YPR0N_BOX
    static uint32_t before = ~0u;
    uint32_t state = charger << 8 | (charger_is & 0xff);
    uint32_t seen = status < 0 ? 0xff : status & (CHG_STATUS | CHG_ENDOFCH);
    if ((state | seen << 16) != before)
        box_event(BOX_CHARGER, status, state);
    before = state | seen << 16;
#endif
}

void charger_close(void)
{
    if (charger == CHARGES && !charger_set(CHARGER_LOW))
        charger_set(CHARGER_OFF);
}
#endif

static bool charging;

unsigned int power_input_status(void)
{
    static int last_connected = -1;
    int status = ascodec_read(AS3514_IRQ_ENRD0);

#ifndef BOOTLOADER
    charger_step(status);
#endif
    if (status < 0)
        return POWER_INPUT_NONE;

    int connected = !!(status & CHG_STATUS);
    charging = connected && !(status & CHG_ENDOFCH);
#ifndef BOOTLOADER
    charging = charging && charger != STOPPED;
#endif

    if (connected != last_connected)
    {
#ifndef BOOTLOADER
        if (last_connected >= 0)
            reset_battery_filter(_battery_voltage());
#endif
        last_connected = connected;
    }

#ifndef BOOTLOADER
    /* Charging stopped (full, time limit) and the battery is below the
     * shut-off level: the cable gives nothing, so it must not keep the low
     * battery switch-off (powermgmt.c query_force_shutdown(), clean_shutdown())
     * from happening. Not while it charges: that is what the 350 mA are for. */
    if (connected && charger == STOPPED &&
        battery_voltage() < battery_level_shutoff)
        return POWER_INPUT_NONE;
#endif
    return connected ? POWER_INPUT_MAIN_CHARGER : POWER_INPUT_NONE;
}

bool charging_state(void)
{
    return charging;
}
