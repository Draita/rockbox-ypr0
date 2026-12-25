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
#include "imx37.h"
#include "gpio-imx37.h"
#include "tzic-imx37.h"

#define GPIO_REG(port, reg) \
    REG32(GPIO1_BASE_ADDR + ((port) - 1) * 0x4000 + (reg))
#define GPIO_DR     0x00
#define GPIO_GDIR   0x04
#define GPIO_PSR    0x08
#define GPIO_ICR(n) (0x0c + 4 * (n))
#define GPIO_IMR    0x14
#define GPIO_ISR    0x18

#define NUM_PORTS   3

static void (*handlers[NUM_PORTS][32])(void);

/* GPIO1_9 selects the voltage of the CPU: nothing here may change it */
static bool may_write(int port, int pin)
{
    return port >= 1 && port <= NUM_PORTS && pin >= 0 && pin < 32 &&
           !(port == 1 && pin == 9);
}

static void port_isr(int port)
{
    uint32_t pending = GPIO_REG(port, GPIO_ISR) & GPIO_REG(port, GPIO_IMR);

    while (pending)
    {
        int pin = find_first_set_bit(pending);
        pending &= pending - 1;
        GPIO_REG(port, GPIO_ISR) = 1u << pin;
        if (handlers[port - 1][pin])
            handlers[port - 1][pin]();
        else
            GPIO_REG(port, GPIO_IMR) &= ~(1u << pin);
    }
}

static void gpio1_isr(void) { port_isr(1); }
static void gpio2_isr(void) { port_isr(2); }
static void gpio3_isr(void) { port_isr(3); }

void gpio_init(void)
{
    static void (* const isrs[NUM_PORTS])(void) =
        { gpio1_isr, gpio2_isr, gpio3_isr };

    /* Directions and outputs stay as they are found */
    for (int port = 1; port <= NUM_PORTS; port++)
    {
        GPIO_REG(port, GPIO_IMR) = 0;
        GPIO_REG(port, GPIO_ISR) = 0xffffffff;
        tzic_enable_int(INT_GPIO1_LOW + (port - 1) * 2, INT_PRIO_DEFAULT,
                        isrs[port - 1]);
        tzic_enable_int(INT_GPIO1_HIGH + (port - 1) * 2, INT_PRIO_DEFAULT,
                        isrs[port - 1]);
    }
}

int gpio_read(int port, int pin)
{
    return GPIO_REG(port, GPIO_PSR) >> pin & 1;
}

static void change_bit(int port, int reg, int pin, bool value)
{
    if (!may_write(port, pin))
        return;

    int oldlevel = disable_irq_save();
    uint32_t old = GPIO_REG(port, reg);
    GPIO_REG(port, reg) = value ? old | 1u << pin : old & ~(1u << pin);
    restore_irq(oldlevel);
}

void gpio_write(int port, int pin, bool value)
{
    change_bit(port, GPIO_DR, pin, value);
}

void gpio_dir(int port, int pin, bool output)
{
    change_bit(port, GPIO_GDIR, pin, output);
}

/* GPIO2_17 low mutes, high does not. It has to be driven both ways, as
 * Samsung's kernel does (0xc01814b8, levels at 0xc01814ec and 0xc0181514): the
 * pad has no pull-up but a keeper (pad control 0x81, read on a player), so an
 * input stays at the level it had last. */
void gpio_mute(bool mute)
{
    gpio_write(2, 17, !mute);
    gpio_dir(2, 17, true);
}

#if CONFIG_TUNER
void gpio_radio_off(void)
{
    gpio_write(2, 19, false);
}
#endif

void iomux_set(uint32_t pad, int mode, int ctl)
{
    unsigned int mux = pad >> 16, pad_ctl = pad & 0xffff;

    /* From 0x230 on are the pad control registers, see imx37.h */
    if (mux < 0x008 || mux >= 0x230 || pad_ctl >= 0x508)
        return;

    REG32(IOMUXC_BASE_ADDR + mux) = mode;
    if (ctl != IOMUX_KEEP && pad_ctl)
        REG32(IOMUXC_BASE_ADDR + pad_ctl) = ctl;
}

void iomux_set_input(int index, int path)
{
    if (index >= 0 && index < 64)
        REG32(IOMUXC_BASE_ADDR + 0x508 + index * 4) = path;
}

void gpio_int_enable(int port, int pin, enum gpio_int_type type,
                     void (*fn)(void))
{
    if (port < 1 || port > NUM_PORTS || pin < 0 || pin > 31 || fn == NULL)
        return;

    int oldlevel = disable_irq_save();
    int icr = GPIO_ICR(pin / 16), shift = pin % 16 * 2;

    handlers[port - 1][pin] = fn;
    GPIO_REG(port, icr) = (GPIO_REG(port, icr) & ~(3u << shift)) |
                          (uint32_t)type << shift;
    GPIO_REG(port, GPIO_ISR) = 1u << pin;
    GPIO_REG(port, GPIO_IMR) |= 1u << pin;
    restore_irq(oldlevel);
}

void gpio_int_disable(int port, int pin)
{
    if (port < 1 || port > NUM_PORTS || pin < 0 || pin > 31)
        return;

    int oldlevel = disable_irq_save();
    GPIO_REG(port, GPIO_IMR) &= ~(1u << pin);
    handlers[port - 1][pin] = NULL;
    restore_irq(oldlevel);
}
