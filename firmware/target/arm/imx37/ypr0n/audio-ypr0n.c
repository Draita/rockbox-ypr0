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
#include <stdio.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "audio.h"
#include "audiohw.h"
#include "power.h"
#include "imx37.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"
#include "ascodec-target.h"
#include "pcm-ypr0n.h"
#include "ramlog.h"
#if defined(USB_ENABLE_AUDIO) && !defined(BOOTLOADER)
#include "usbstack/usb_audio.h"
#endif

/** Mute **/

void audio_ypr0n_mute(bool mute)
{
    /* If the volume can't be set, nobody knows how loud it would be */
    gpio_mute(mute || !pmu_identified());
    /* Times as the kernel: 50 + 100 ms and 100 ms */
    sleep(mute ? HZ * 15 / 100 : HZ / 10);
    /* Then the kernel lets go of the pin, and the pad keeps the level. Muted
     * it stays driven here. */
    if (!mute && pmu_identified())
        gpio_dir(2, 17, false);
}

void audio_ypr0n_close(void)
{
#if defined(USB_ENABLE_AUDIO) && !defined(BOOTLOADER)
    usb_audio_stop_ramp();      /* or it sets the volume after the close */
#endif
    audio_ypr0n_mute(true);
    audiohw_close();
#if CONFIG_TUNER
    /* Part of the sound: this comes before power off and before sleep */
    tuner_power(false);
#endif
}

#ifndef BOOTLOADER
void audio_ypr0n_reopen(void)
{
    audio_ypr0n_mute(true);
    audiohw_preinit();
    audiohw_postinit();
    audio_ypr0n_mute(false);
}
#endif

/** Clocks, pads, routing. As the kernel at 0xc002749c and 0xc01834e4 **/

#define CCM_CSCMR1          REG32(CCM_BASE_ADDR + 0x34)
#define CSCMR1_SSI2_MASK    ((3 << 12) | (1 << 9))
#define CSCMR1_SSI2_CKIH    (3 << 12)   /* the external 22.5792 MHz clock */
#define CCM_CS2CDR          REG32(CCM_BASE_ADDR + 0x44)
#define CS2CDR_SSI2_MASK    0x1ff
#define CS2CDR_SSI2_DIV2    0x40        /* 11.2896 MHz */

#define SPBA_SSI2           REG32(SPBA_CTRL_BASE_ADDR + 0x14)
#define SPBA_CPU_AND_SDMA   5

/* Port 2 is wired to SSI2, port 5 to the codec */
#define AUDMUX_PTCR2        REG32(AUDMUX_BASE_ADDR + 0x08)
#define AUDMUX_PDCR2        REG32(AUDMUX_BASE_ADDR + 0x0c)
#define AUDMUX_PTCR5        REG32(AUDMUX_BASE_ADDR + 0x20)
#define AUDMUX_PDCR5        REG32(AUDMUX_BASE_ADDR + 0x24)

/* Pad settings for a group of pads that has no mux register */
#define IOMUXC_GROUP_H5     REG32(IOMUXC_BASE_ADDR + 0x4ec)

/* What the kernel does once, when its sound driver starts (AS3543Init from
 * 0xc0181c30, AS3543SetPLL at 0xc0181b34), in its order: supply, then clock.
 * Only what isn't there yet: after Linux nothing. Each supply register has to
 * read back right before anything after it is written. */
static void codec_power(void)
{
    static const struct { uint8_t reg, sub, value; } want[] =
    {
#ifndef BOOTLOADER
        { 0x18, 6, 0x68 }, { 0x18, 7, 0x33 },
#endif
        { 0x1a, 5, 0x00 }, { 0x1a, 2, 0xcc }, { 0x1a, 7, 0x01 },
    };

    bool supply = true;

    for (unsigned int i = 0; i < ARRAYLEN(want); i++)
    {
        const int reg = want[i].reg, sub = want[i].sub, value = want[i].value;

        if (!supply)
        {
            ramlog_printf("codec: %02x.%d not written", reg, sub);
            continue;
        }
        int now = pmu_read(reg, sub);
        if (now >= 0 && now != value)
        {
            int old = now;
            int rc = pmu_write(reg, sub, value);
            now = pmu_read(reg, sub);
            ramlog_printf("codec: %02x.%d was %02x, now %02x (%d)", reg, sub,
                          old, now, rc);
            if (rc < 0 && reg == 0x18)
                supply = false;
        }
        else if (now < 0)
            ramlog_printf("codec: error %d reading %02x.%d", now, reg, sub);
        if (reg == 0x18 && now != value)
            supply = false;
    }
}

void audio_ypr0n_init(void)
{
    gpio_mute(true);
    iomux_set(PAD_AUD3_BB_FS, IOMUX_ALT4, IOMUX_KEEP);
    audio_ypr0n_mute(true);

    /* Linux keeps the source and divider like this from its first 44.1 kHz
     * file on. No PLL is involved. */
    if ((CCM_CSCMR1 & CSCMR1_SSI2_MASK) != CSCMR1_SSI2_CKIH)
        CCM_CSCMR1 = (CCM_CSCMR1 & ~CSCMR1_SSI2_MASK) | CSCMR1_SSI2_CKIH;
    if ((CCM_CS2CDR & CS2CDR_SSI2_MASK) != CS2CDR_SSI2_DIV2)
        CCM_CS2CDR = (CCM_CS2CDR & ~CS2CDR_SSI2_MASK) | CS2CDR_SSI2_DIV2;

    ccm_gate(CG_SPBA, true);
    ccm_gate(CG_SSI2_IPG, true);
    ccm_gate(CG_SSI2, true);

    if ((SPBA_SSI2 & 7) != SPBA_CPU_AND_SDMA)
        SPBA_SSI2 = SPBA_CPU_AND_SDMA;

    /* Bit and frame clock go from port 2 to port 5, data as well */
    AUDMUX_PTCR2 = 0;
    AUDMUX_PDCR2 = 0;
    AUDMUX_PDCR5 = 0;
    AUDMUX_PTCR5 = 0;
    AUDMUX_PTCR2 = 0x00000800;
    AUDMUX_PDCR2 = 0x00008000;
    AUDMUX_PTCR5 = 0x8c400800;
    AUDMUX_PDCR5 = 0x00002000;

    iomux_set(PAD_AUD5_WB_TXD, IOMUX_ALT0, 0xc5);
    iomux_set(PAD_AUD5_WB_RXD, IOMUX_ALT0, 0xc5);
    iomux_set(PAD_AUD5_WB_CK, IOMUX_ALT0, 0xe5);
    iomux_set(PAD_AUD5_WB_FS, IOMUX_ALT0, 0xe5);
    IOMUXC_GROUP_H5 = 0x100;
    /* The kernel sets this one together with the others, purpose unknown */
    iomux_set(PAD_GPIO1_6, IOMUX_ALT2, IOMUX_KEEP);

    codec_power();
}

#ifndef BOOTLOADER

int audio_channels = 2;
int audio_output_source = AUDIO_SRC_PLAYBACK;

void audio_set_output_source(int source)
{
    if (source < AUDIO_SRC_PLAYBACK || source >= AUDIO_NUM_SOURCES)
        source = AUDIO_SRC_PLAYBACK;

    audio_output_source = source;
}

#if INPUT_SRC_CAPS != 0
static int last_source = AUDIO_SRC_PLAYBACK;

/* The radio's line input, muted while the chip is switched on or off: that
 * would click. Straight to the chip, because as3514.c keeps what
 * audiohw_set_monitor() wants. */
void audio_ypr0n_line_mute(bool mute)
{
    if (last_source != AUDIO_SRC_FMRADIO)
        return;

    for (int reg = AS3514_LINE_IN1_R; reg <= AS3514_LINE_IN1_L; reg++)
    {
        int old = pmu_read(reg, 0);
        int new = mute ? old & ~0x20 : old | 0x20;
        if (old >= 0 && new != old)
            pmu_write(reg, 0, new);
    }
}

void audio_input_mux(int source, unsigned flags)
{
    (void)flags;

    if (source != last_source)
        audiohw_set_monitor(source == AUDIO_SRC_FMRADIO);

    last_source = source;
}
#endif

#endif /* BOOTLOADER */
