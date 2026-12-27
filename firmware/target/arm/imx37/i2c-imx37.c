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
#include "imx37.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"
#include "i2c-imx37.h"
#include "ramlog.h"
#include "blackbox-ypr0n.h"

/* Same steps as Linux (mxc_i2c_xfer, kernel 0xc01402ec), but polled: a byte
 * takes 90 us and only a few are sent at a time. */
#define I2C_REG(base, reg)  REG16((base) + (reg))
#define IADR    0x00
#define IFDR    0x04
#define I2CR    0x08
#define I2SR    0x0c
#define I2DR    0x10

#define I2CR_IEN    (1 << 7)
#define I2CR_IIEN   (1 << 6)
#define I2CR_MSTA   (1 << 5)
#define I2CR_MTX    (1 << 4)
#define I2CR_TXAK   (1 << 3)

#define I2SR_IBB    (1 << 5)
#define I2SR_IAL    (1 << 4)
#define I2SR_IIF    (1 << 1)
#define I2SR_RXAK   (1 << 0)

#define I2C_HZ      100000
/* A byte takes 0.1 ms, a slow chip may hold the clock a while */
#define TIMEOUT_US  5000

struct i2c_bus
{
    unsigned int base;
    int gate;
    struct mutex mtx;
    /* The lines as GPIO, and the pads for both uses */
    int port, scl, sda;
    uint32_t scl_pad, sda_pad;
    int gpio_mode, i2c_mode, pad_ctl;
    int scl_input;          /* input select register, data has the next one */
};

/* Pads as Linux's gpio_i2c_active(1), kernel 0xc002767c */
static struct i2c_bus pmu_bus =
{
    .base = I2C2_BASE_ADDR, .gate = CG_I2C2, .port = 1, .scl = 0, .sda = 1,
    .scl_pad = PAD_GPIO1_0, .sda_pad = PAD_GPIO1_1,
    .gpio_mode = IOMUX_ALT0 | IOMUX_SION, .i2c_mode = IOMUX_ALT2 | IOMUX_SION,
    .pad_ctl = 0x1ec, .scl_input = 48,
};

#if CONFIG_TUNER
/* gpio_i2c_active(0), kernel 0xc00275dc. MBoot uses the lines as GPIO too. */
static struct i2c_bus radio_bus =
{
    .base = I2C1_BASE_ADDR, .gate = CG_I2C1, .port = 2, .scl = 12, .sda = 13,
    .scl_pad = PAD_I2C1_CLK, .sda_pad = PAD_I2C1_DAT,
    .gpio_mode = IOMUX_ALT4, .i2c_mode = IOMUX_ALT0,
    .pad_ctl = 0xa8, .scl_input = 46,
};
#endif

/* Divider for IFDR, the first that is not too fast (BSP, i2c_clk_table) */
static int clock_setting(void)
{
    static const struct { unsigned char reg; unsigned short div; } table[] =
    {
        { 0x20,   22 }, { 0x21,   24 }, { 0x22,  26 }, { 0x23,   28 },
        { 0x00,   30 }, { 0x01,   32 }, { 0x02,  36 }, { 0x03,   42 },
        { 0x04,   48 }, { 0x05,   52 }, { 0x06,  60 }, { 0x07,   72 },
        { 0x08,   80 }, { 0x09,   88 }, { 0x0a, 104 }, { 0x0b,  128 },
        { 0x0c,  144 }, { 0x0d,  160 }, { 0x0e, 192 }, { 0x0f,  240 },
        { 0x10,  288 }, { 0x11,  320 }, { 0x12, 384 }, { 0x13,  480 },
        { 0x14,  576 }, { 0x15,  640 }, { 0x16, 768 }, { 0x17,  960 },
        { 0x18, 1152 }, { 0x19, 1280 }, { 0x1a, 1536 },
    };
    unsigned int div = (ccm_get_perclk() + I2C_HZ - 1) / I2C_HZ;

    for (unsigned int i = 0; i < ARRAYLEN(table); i++)
        if (table[i].div >= div)
            return table[i].reg;

    return 0x1f; /* the slowest */
}

/* A line is pulled low, or released */
static void line(int port, int pin, bool high)
{
    gpio_dir(port, pin, !high);
    udelay(5);
}

/* Linux may have been stopped halfway through a transfer, with the chip
 * holding the data line low. Clock it only until it lets go: further clocks
 * could complete a byte, which the chip would take as the next register's
 * value. The stop condition then drops what it had of that byte. */
static void free_bus(const struct i2c_bus *bus)
{
    const int port = bus->port, scl = bus->scl, sda = bus->sda;

    /* Released before the pads change over, so that nothing is ever driven
     * by accident */
    gpio_dir(port, scl, false);
    gpio_dir(port, sda, false);
    gpio_write(port, scl, false);
    gpio_write(port, sda, false);
    iomux_set(bus->scl_pad, bus->gpio_mode, IOMUX_KEEP);
    iomux_set(bus->sda_pad, bus->gpio_mode, IOMUX_KEEP);
    udelay(20);

    if (gpio_read(port, sda))
        return;

    int clocks = 0;
    while (!gpio_read(port, sda) && clocks < 9)
    {
        line(port, scl, false);
        line(port, scl, true);
        clocks++;
    }

    line(port, scl, false);
    line(port, sda, false);
    line(port, scl, true);
    line(port, sda, true);
    ramlog_printf("I2C: data line was held low, %s after %d clocks",
                  gpio_read(port, sda) ? "free" : "still low", clocks);
}

static void bus_init(const struct i2c_bus *bus)
{
    /* Off, so that the module lets go of the lines as well */
    ccm_gate(bus->gate, true);
    I2C_REG(bus->base, I2CR) = 0;
    ccm_gate(bus->gate, false);
    free_bus(bus);

    iomux_set_input(bus->scl_input, 1);
    iomux_set(bus->scl_pad, bus->i2c_mode, bus->pad_ctl);
    iomux_set_input(bus->scl_input + 1, 1);
    iomux_set(bus->sda_pad, bus->i2c_mode, bus->pad_ctl);
}

void i2c_init(void)
{
    mutex_init(&pmu_bus.mtx);
    bus_init(&pmu_bus);
}

/* Wait until a bit of I2SR is set or clear */
static bool wait_status(unsigned int base, int bit, bool set)
{
    unsigned long start = usec_timer();

    /* The count is for the case that the timer stands still */
    for (int i = 0; i < 1000000; i++)
    {
        if (!!(I2C_REG(base, I2SR) & bit) == set)
            return true;
        if (usec_timer() - start > TIMEOUT_US)
            break;
    }

    return !!(I2C_REG(base, I2SR) & bit) == set;
}

/* Wait for the end of a byte */
static int wait_byte(unsigned int base)
{
    if (!wait_status(base, I2SR_IIF, true))
        return I2C_E_TIMEOUT;

    int status = I2C_REG(base, I2SR);
    I2C_REG(base, I2SR) = 0;
    return status & I2SR_IAL ? I2C_E_ARB : status & I2SR_RXAK;
}

static int send_byte(unsigned int base, int byte)
{
    I2C_REG(base, I2DR) = byte;
    int rc = wait_byte(base);
    return rc > 0 ? I2C_E_NACK : rc;
}

static int start(unsigned int base, int addr, bool read)
{
    if (!wait_status(base, I2SR_IBB, false))
        return I2C_E_BUSY;

    I2C_REG(base, I2CR) |= I2CR_MSTA;
    if (!wait_status(base, I2SR_IBB, true))
        return I2C_E_ARB;

    I2C_REG(base, I2CR) |= I2CR_MTX;
    return send_byte(base, addr << 1 | read);
}

static void stop(unsigned int base)
{
    I2C_REG(base, I2CR) &= ~(I2CR_MSTA | I2CR_MTX | I2CR_TXAK);
    wait_status(base, I2SR_IBB, false);
}

static int receive(unsigned int base, uint8_t *buf, int n)
{
    int ctl = I2C_REG(base, I2CR) & ~(I2CR_MTX | I2CR_TXAK);

    I2C_REG(base, I2CR) = n == 1 ? ctl | I2CR_TXAK : ctl;
    (void)I2C_REG(base, I2DR);  /* starts the first byte */

    for (int i = 0; i < n; i++)
    {
        int rc = wait_byte(base);
        if (rc < 0)
            return rc;

        /* Reading starts the next byte: say before it that it's the last, or
         * stop if there is no next */
        if (i == n - 1)
            I2C_REG(base, I2CR) = ctl & ~I2CR_MSTA;
        else if (i == n - 2)
            I2C_REG(base, I2CR) = ctl | I2CR_TXAK;
        buf[i] = I2C_REG(base, I2DR);
    }

    return 0;
}

static volatile bool busy;

bool i2c_busy(void)
{
    return busy;
}

/* Writes nout bytes, then reads nin. Either may be 0. */
static int transfer(struct i2c_bus *bus, int addr, const uint8_t *out,
                    int nout, uint8_t *in, int nin)
{
    const unsigned int base = bus->base;
    int rc = 0;

    if (nout < 0 || nin < 0 || nout + nin < 1)
        return I2C_E_LENGTH;

    mutex_lock(&bus->mtx);
    busy = true;            /* nothing in here gives up the CPU */
#ifdef YPR0N_BOX
    uint32_t event = box_i2c(addr, out, nout, nin);
#endif
    BOX_TEST_HANG(4);
    ccm_gate(bus->gate, true);

    I2C_REG(base, IFDR) = clock_setting();
    I2C_REG(base, I2SR) = 0;
    /* The interrupt itself stays off in the TZIC, but the flag needs it */
    I2C_REG(base, I2CR) = I2CR_IEN;
    I2C_REG(base, I2CR) = I2CR_IEN | I2CR_IIEN;

    if (nout > 0)
    {
        rc = start(base, addr, false);
        for (int i = 0; rc == 0 && i < nout; i++)
            rc = send_byte(base, out[i]);
        stop(base);
    }

    /* Not a repeated start: Samsung's code uses a stop here as well */
    if (nin > 0 && rc == 0)
    {
        rc = start(base, addr, true);
        if (rc == 0)
            rc = receive(base, in, nin);
        stop(base);
    }

    I2C_REG(base, I2CR) = 0;
    ccm_gate(bus->gate, false);
    busy = false;
#ifdef YPR0N_BOX
    box_i2c_end(event, rc, nin > 0 ? in[0] : -1);
#endif
    mutex_unlock(&bus->mtx);

    return rc;
}

int i2c_read_pmu(int reg, uint8_t *buf, int n)
{
    uint8_t out = reg;
    return n < 1 ? I2C_E_LENGTH :
                   transfer(&pmu_bus, PMU_I2C_ADDR, &out, 1, buf, n);
}

int i2c_write_pmu(int reg, uint8_t value)
{
    uint8_t out[] = { reg, value };
    return transfer(&pmu_bus, PMU_I2C_ADDR, out, sizeof (out), NULL, 0);
}

#if CONFIG_TUNER
void i2c_radio_init(void)
{
    mutex_init(&radio_bus.mtx);
    bus_init(&radio_bus);
}

void i2c_radio_free(void)
{
    mutex_lock(&radio_bus.mtx);
    bus_init(&radio_bus);
    mutex_unlock(&radio_bus.mtx);
}

int i2c_radio_read(uint8_t *buf, int n)
{
    return transfer(&radio_bus, RADIO_I2C_ADDR, NULL, 0, buf, n);
}

int i2c_radio_write(const uint8_t *buf, int n)
{
    return transfer(&radio_bus, RADIO_I2C_ADDR, buf, n, NULL, 0);
}

#ifdef YPR0N_USB_HW
int i2c_cable_type(void)
{
    /* The only register that is ever asked for */
    static const uint8_t reg = 0x0a;
    uint8_t type;
    int rc = transfer(&radio_bus, CABLE_I2C_ADDR, &reg, 1, &type, 1);
    return rc < 0 ? rc : type;
}
#endif
#endif
