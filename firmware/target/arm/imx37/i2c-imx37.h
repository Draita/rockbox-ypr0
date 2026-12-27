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
#ifndef I2C_IMX37_H
#define I2C_IMX37_H

#include <stdint.h>
#include "config.h"

/* The power chip (AS3543) is on I2C2, GPIO1_0/1. The radio (Si4709) is on I2C1,
 * GPIO2_12/13, together with the cable detector at 0x25, which is left alone. */
#define PMU_I2C_ADDR    0x46
#define RADIO_I2C_ADDR  0x10

#define I2C_E_LENGTH    (-1)
#define I2C_E_BUSY      (-2)    /* bus never became free */
#define I2C_E_TIMEOUT   (-3)
#define I2C_E_NACK      (-4)
#define I2C_E_ARB       (-5)    /* arbitration lost */

void i2c_init(void);
/* For a restart from an interrupt: a transfer is under way. If it is cut off the
 * chip can hold the data line low, and MBoot, which can't reach the power chip
 * then, restarts for ever with the light on. */
bool i2c_busy(void);
/* Return 0, or < 0 on error. Every wait has a time limit. Not for interrupt
 * handlers: another transfer may be going on. */
int i2c_read_pmu(int reg, uint8_t *buf, int n);
/* Only for pmu_write() in ascodec-ypr0n.c, which checks the value */
int i2c_write_pmu(int reg, uint8_t value);

#if CONFIG_TUNER
/* Only for radio-ypr0n.c. The chip has no register addresses: reading starts
 * at its register 0x0a, writing at 0x02. */
void i2c_radio_init(void);
void i2c_radio_free(void);  /* after an error, when a line may be held */
int i2c_radio_read(uint8_t *buf, int n);
int i2c_radio_write(const uint8_t *buf, int n);
#ifdef YPR0N_USB_HW
/* What the cable detector (SC900776) found, its register 0x0a: 0x04 a PC, 0x40
 * a charger (minivet_get_devicetype, kernel 0xc0140fc8). < 0 on error. Never
 * writes to that chip, and never reads 3 and 4, which reading clears. */
#define CABLE_I2C_ADDR  0x25
int i2c_cable_type(void);
#endif
#endif

#endif /* I2C_IMX37_H */
