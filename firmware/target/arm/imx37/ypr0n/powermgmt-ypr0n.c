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

/* The charger is never set up here, only looked at: it goes on as Linux left
 * it, and is safe by itself (the chip regulates). */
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
