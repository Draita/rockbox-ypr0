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
#include "kernel.h"
#include "button.h"
#include "gpio-imx37.h"
#include "imx37.h"
#include "ramlog.h"
#include "blackbox-ypr0n.h"

/* Pins as in gpio-ypr.h. Linux or cold_board() has set up the pads. */
static const struct { uint8_t port, pin; uint16_t button; } keys[] =
{   /* pressed = low */
    { 3,  9, BUTTON_UP },
    { 3,  8, BUTTON_DOWN },
    { 3,  5, BUTTON_SELECT },
    { 2, 28, BUTTON_LEFT },
    { 3,  7, BUTTON_RIGHT },
    { 2, 29, BUTTON_BACK },
    { 2, 30, BUTTON_USER },
    { 2, 31, BUTTON_MENU },
};

void button_init_device(void)
{
}

static volatile unsigned int presses;       /* of Power */
static unsigned int presses_before;

/* From every look at the buttons, the tick's among them. When Power goes up it
 * can bounce, so down again within 50 ms is the same press. */
static void count_power(bool down)
{
    static bool was_down;
    static long up_since;

    if (down == was_down)
        return;
    was_down = down;
    if (!down)
        up_since = current_tick;
    else if (TIME_AFTER(current_tick, up_since + HZ/20))
        presses++;
}

void button_watch_power(void)
{
    presses_before = presses;
}

bool button_power_tapped(void)
{
    return presses != presses_before;
}

void button_drop_press(void)
{
    long start = current_tick;
    for (int i = 0; i < 250 && button_read_device() != BUTTON_NONE; i++)
    {
        wdt_feed();
        sleep(HZ / 50);
    }
    /* Tells a press from something that looks like one */
    ramlog_printf("button: up after %ld ms", (current_tick - start) * 1000/HZ);
    sleep(HZ / 10);
    button_clear_queue();
}

#ifdef YPR0N_BOX
static volatile unsigned int all_presses;
static volatile int pins;               /* at the last look, without the PC's */

unsigned int box_presses(void)
{
    return all_presses;
}

/* The pins, which the tick reads, 30 ms the same. So nothing that waits in the queue
 * counts. */
bool box_real_press(int ticks)
{
    const long end = current_tick + ticks;
    bool released = false, good = false;
    int same = 0, before = -1;

    while (!good && TIME_BEFORE(current_tick, end))
    {
        const int now = pins;
        same = now == before ? same + 1 : 0;
        before = now;
        if (same >= 3)
        {
            released = released || now == BUTTON_NONE;
            good = released && now == BUTTON_SELECT;
        }
        sleep(1);
    }
    button_drop_press();
    return good;
}
#endif

int button_read_device(void)
{
    int buttons = BUTTON_NONE;

    for (unsigned int i = 0; i < ARRAYLEN(keys); i++)
        if (!gpio_read(keys[i].port, keys[i].pin))
            buttons |= keys[i].button;

    if (gpio_read(2, 16)) /* this one is high */
        buttons |= BUTTON_POWER;
#ifdef YPR0N_BOX
    pins = buttons;
#endif
#if defined(YPR0N_BOX) && defined(YPR0N_USB)
    buttons |= box_usb_buttons();
#endif
    count_power(buttons & BUTTON_POWER);
#ifdef YPR0N_BOX
    static int before;
    if (buttons != before)
        box_event(BOX_BUTTON, buttons, 0);
    if (buttons && !before)
        all_presses++;
    before = buttons;
#endif

    return buttons;
}

bool headphones_inserted(void)
{
    return !gpio_read(1, 5);
}
