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
#ifndef ASCODEC_TARGET_H
#define ASCODEC_TARGET_H

#include <stdbool.h>
#include <stdint.h>

/* The only way to write to the AS3543. `sub` is the sub-register for the
 * registers that have them (0x17 to 0x1b), 0 for all others. Values that are
 * not on the list in pmu-list.c are refused and logged.
 * Returns 0, PMU_REFUSED, or an I2C error. */
#define PMU_REFUSED (-100)
int pmu_write(int reg, int sub, int value);
/* Returns the value or an error < 0 */
int pmu_read(int reg, int sub);

/* The charger, 0x19.1, always 4.20 V. Samsung writes the same three:
 * r0pmu.ko 0x1b0 to 0x204 (FULL and OFF) and 0x2e0 to 0x324 (LOW). */
#define CHARGER_LOW     0x0c    /* 55 mA */
#define CHARGER_FULL    0x5c    /* 350 mA */
#define CHARGER_OFF     0x5d

/* pmu-list.c, no hardware: is this write on the list? */
int pmu_write_allowed(int reg, int sub, int value);

/* ascodec_init() reads register 0x20 (value, or an error < 0). Unless that is
 * what the loader read under Linux (-1: unknown), all writes are refused. */
extern int pmu_id, pmu_id_expected;
bool pmu_identified(void);
/* In powermgmt-ypr0n.c: restarts when the battery can't be measured any more */
void battery_watch_init(void);
/* The same file. Before switching off: nobody watches the charger then */
void charger_close(void);
/* The same file: 350 mA is on. Then Rockbox does not switch itself off. */
bool charger_is_charging(void);
/* The same file, for sleep. Works with interrupts off. */
enum sleep_battery { SLEEP_BATTERY_GOOD, SLEEP_BATTERY_LOW, SLEEP_BATTERY_LOST };
enum sleep_battery battery_in_sleep(void);

/* How many writes were refused since the start */
extern unsigned int pmu_refused;

#endif /* ASCODEC_TARGET_H */
