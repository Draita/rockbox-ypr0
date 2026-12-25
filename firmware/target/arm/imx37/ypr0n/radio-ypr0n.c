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
#include "string.h"
#include "power.h"
#include "fmradio_i2c.h"
#include "imx37.h"
#include "gpio-imx37.h"
#include "i2c-imx37.h"
#include "pcm-ypr0n.h"
#include "radio-ypr0n.h"
#include "ramlog.h"

/* The Si4709 behind si4700.c. GPIO2_19 is its reset: high = on. From two
 * sources, si4709.ko (si4709_power_on at 0x2c4, si4709_power_off at 0x238:
 * GPIO mode ALT4, pad 5, 100 ms) and hosted radio-ypr.c. Neither switches a
 * supply or a clock for the chip.
 * Not used: the chip's interrupt line on GPIO1_4. As in hosted Rockbox RDS is
 * polled. */

static struct mutex radio_mtx;
static bool powered;

static void reset_pin_init(void)
{
    /* Low before it becomes an output */
    gpio_radio_off();
    iomux_set(PAD_AUD5_RXC, IOMUX_ALT4, PAD_CTL_SRE_FAST | PAD_CTL_DRV_HIGH);
    gpio_dir(2, 19, true);
}

void radio_ypr0n_init(void)
{
    mutex_init(&radio_mtx);
    reset_pin_init();
    i2c_radio_init();
}

/* After sleeping, with the radio off: pins and bus as at the start */
void radio_ypr0n_resume(void)
{
    mutex_lock(&radio_mtx);
    if (!powered)
    {
        reset_pin_init();
        i2c_radio_free();
    }
    mutex_unlock(&radio_mtx);
}

bool tuner_power(bool on)
{
    mutex_lock(&radio_mtx);
    bool was = powered;

    if (on && !was)
    {
        /* si4700.c switches off and on again at once: a real reset pulse */
        sleep(HZ / 50);
        audio_ypr0n_line_mute(true); /* changing the volume unmutes it */
        gpio_write(2, 19, true);
        sleep(HZ / 10);
        audio_ypr0n_line_mute(false);
    }
    else if (!on)
    {
        if (was)
            audio_ypr0n_line_mute(true);
        gpio_radio_off();
    }
    powered = on;
    mutex_unlock(&radio_mtx);

    return was;
}

bool tuner_powered(void)
{
    return powered;
}

/* A second failure in a row switches the radio off. si4700.c doesn't look at
 * errors, but it asks tuner_powered(), and with the zeros it gets here there is
 * no chip, no station and no RDS. */
static int transfer(unsigned char *in, const unsigned char *out, int count)
{
    int rc = I2C_E_TIMEOUT;

    mutex_lock(&radio_mtx);
    for (int i = 0; powered && i < 2; i++)
    {
        rc = in ? i2c_radio_read(in, count) : i2c_radio_write(out, count);
        if (rc == 0)
            break;
        i2c_radio_free();
    }

    if (rc < 0)
    {
        if (powered)
        {
            ramlog_printf("radio: I2C error %d, switched off", rc);
            audio_ypr0n_line_mute(true);
        }
        gpio_radio_off();
        powered = false;
        if (in)
            memset(in, 0, count);
    }
    mutex_unlock(&radio_mtx);

    return rc;
}

int fmradio_i2c_write(unsigned char address, const unsigned char *buf,
                      int count)
{
    (void)address;
    return transfer(NULL, buf, count);
}

int fmradio_i2c_read(unsigned char address, unsigned char *buf, int count)
{
    (void)address;
    return transfer(buf, NULL, count);
}
