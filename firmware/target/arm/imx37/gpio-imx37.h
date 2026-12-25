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
#ifndef GPIO_IMX37_H
#define GPIO_IMX37_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"

/* Ports are numbered 1 to 3, as in GPIO2_16. GPIO1_9 selects the CPU voltage
 * and is refused by everything that writes. */
void gpio_init(void);
int  gpio_read(int port, int pin);              /* 0 or 1, the pin itself */
void gpio_write(int port, int pin, bool value);
void gpio_dir(int port, int pin, bool output);
/* The headphone output's mute pin, at any time and from any context */
void gpio_mute(bool mute);
#if CONFIG_TUNER
/* Holds the radio chip in reset, at any time and from any context. Only sets
 * the level: radio_ypr0n_init() makes the pin an output. */
void gpio_radio_off(void);
#else
#define gpio_radio_off() do {} while (0)
#endif

/* mode: IOMUX_ALTn, with IOMUX_SION if the input is needed as well
 * ctl:  PAD_CTL_x flags, or IOMUX_KEEP to leave the pad control register */
#define IOMUX_ALT0          0
#define IOMUX_ALT1          1
#define IOMUX_ALT2          2
#define IOMUX_ALT3          3
#define IOMUX_ALT4          4
#define IOMUX_ALT5          5
#define IOMUX_ALT6          6
#define IOMUX_ALT7          7
#define IOMUX_SION          (1 << 4)
#define IOMUX_KEEP          (-1)

#define PAD_CTL_SRE_FAST        (1 << 0)
#define PAD_CTL_DRV_LOW         (0 << 1)
#define PAD_CTL_DRV_MEDIUM      (1 << 1)
#define PAD_CTL_DRV_HIGH        (2 << 1)
#define PAD_CTL_DRV_MAX         (3 << 1)
#define PAD_CTL_ODE_OPENDRAIN   (1 << 3)
#define PAD_CTL_100K_PD         (0 << 4)
#define PAD_CTL_47K_PU          (1 << 4)
#define PAD_CTL_100K_PU         (2 << 4)
#define PAD_CTL_22K_PU          (3 << 4)
#define PAD_CTL_PUE_KEEPER      (0 << 6)
#define PAD_CTL_PUE_PULL        (1 << 6)
#define PAD_CTL_PKE_ENABLE      (1 << 7)
#define PAD_CTL_HYS_ENABLE      (1 << 8)
#define PAD_CTL_DDR_INPUT       (1 << 9)
#define PAD_CTL_DRV_VOT_HIGH    (1 << 13)

void iomux_set(uint32_t pad, int mode, int ctl);
/* Input select ("daisy chain") register, index as in the BSP's iomux.h */
void iomux_set_input(int index, int path);

enum gpio_int_type
{
    GPIO_INT_LOW_LEVEL  = 0,
    GPIO_INT_HIGH_LEVEL = 1,
    GPIO_INT_RISE_EDGE  = 2,
    GPIO_INT_FALL_EDGE  = 3,
};
/* fn runs in interrupt context; the status bit is cleared before it */
void gpio_int_enable(int port, int pin, enum gpio_int_type type,
                     void (*fn)(void));
void gpio_int_disable(int port, int pin);

#endif /* GPIO_IMX37_H */
