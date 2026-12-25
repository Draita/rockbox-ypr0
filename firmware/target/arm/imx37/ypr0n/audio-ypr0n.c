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
#include "audio.h"
#include "audiohw.h"
#include "power.h"
#include "imx37.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"
#include "ascodec-target.h"
#include "pcm-ypr0n.h"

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

#else /* BOOTLOADER */

/** Stage 4 of the test program **/

#include "button.h"
#include "pcm-internal.h"
#include "pcm_sink.h"
#include "ascodec-target.h"
#include "console-ypr0n.h"
#include "ypr0n-stages.h"

/* Tenths of a dB. The tone itself is 12 dB below full scale, so the loudest
 * this can get is 42 dB below what the output can do. */
#define VOL_START           (-540)
#define VOL_MIN             (-690)
#define VOL_MAX             (-300)
#define VOL_STEP            30

/* Made in the interrupt while the FIFO holds 90 us, so keep it short */
#define TONE_FRAMES         128
#define TONE_AMPLITUDE      8192
#define PHASE_STEP          42852281u /* 440 / 44100 * 2^32 */
#define GAIN_ONE            32768
#define GAIN_STEP           2   /* per frame: fades take 0.37 s */

/* pcm.c is not part of the test program. This is what pcm-internal.h and the
 * driver need of it. */
volatile pcm_play_callback_type pcm_callback_for_more;
volatile pcm_status_callback_type pcm_play_status_callback;
volatile bool pcm_playing;

static int16_t tone_buf[2][TONE_FRAMES * 2] __attribute__((aligned(32)));
static int tone_cur;
static uint32_t tone_phase;
static int gain[2];
static volatile int gain_target[2];

/* Sine of phase / 2^32 turns, 4096 = 1. Fifth order, error below 0.1%. */
static int sine(uint32_t phase)
{
    int32_t x = phase >> 17;        /* 8192 = quarter turn */
    int32_t c = (int32_t)((uint32_t)x << 17);

    x -= 8192;
    x = (int32_t)((uint32_t)x << 18) >> 18;
    x = (x * x) >> 12;
    int32_t y = 19900 - ((x * 3516) >> 14);
    y = 4096 - ((x * y) >> 16);
    return c >= 0 ? y : -y;
}

static void tone_make(int16_t *buf)
{
    for (int i = 0; i < TONE_FRAMES; i++)
    {
        int s = sine(tone_phase) * (TONE_AMPLITUDE / 4096);
        tone_phase += PHASE_STEP;

        for (int ch = 0; ch < 2; ch++)
        {
            int target = gain_target[ch];
            if (gain[ch] < target)
                gain[ch] = MIN(gain[ch] + GAIN_STEP, target);
            else if (gain[ch] > target)
                gain[ch] = MAX(gain[ch] - GAIN_STEP, target);
            *buf++ = (s * gain[ch]) >> 15;
        }
    }
}

bool pcm_play_dma_complete_callback(enum pcm_dma_status status,
                                    const void **addr, size_t *size)
{
    (void)status;
    tone_cur ^= 1;
    *addr = tone_buf[tone_cur];
    *size = sizeof (tone_buf[0]);
    return true;
}

/* The buffer returned above is playing, make the other one */
static enum pcm_dma_status tone_status(enum pcm_dma_status status)
{
    tone_make(tone_buf[tone_cur ^ 1]);
    return status;
}

static void tone_start(void)
{
    gain[0] = gain[1] = 0;
    gain_target[0] = gain_target[1] = 0;
    tone_cur = 0;
    tone_phase = 0;
    tone_make(tone_buf[0]);
    tone_make(tone_buf[1]);
    pcm_play_status_callback = tone_status;
    builtin_pcm_sink.ops.play(tone_buf[0], sizeof (tone_buf[0]));
    pcm_playing = true;
}

static void tone_stop(void)
{
    builtin_pcm_sink.ops.stop();
    pcm_playing = false;
}

static void tone_sides(bool left, bool right)
{
    gain_target[0] = left ? GAIN_ONE : 0;
    gain_target[1] = right ? GAIN_ONE : 0;
}

/* The registers Linux sets when it loads its sound driver and that we never
 * write. Without them the codec has no supply or no clock. */
static bool codec_as_linux_left_it(void)
{
    static const struct { uint8_t reg, sub, value; } want[] =
    {
        { 0x18, 6, 0x68 }, { 0x18, 7, 0x33 },
        { 0x1a, 2, 0xcc }, { 0x1a, 5, 0x00 }, { 0x1a, 7, 0x01 },
    };
    bool ok = true;

    for (unsigned int i = 0; i < ARRAYLEN(want); i++)
    {
        int val = pmu_read(want[i].reg, want[i].sub);
        bool same = val == want[i].value;
        con_printf("codec %02x.%d = %02x%s\n", want[i].reg, want[i].sub,
                   (unsigned)val & 0xff, same ? "" : " UNEXPECTED");
        ok = ok && same;
    }

    return ok;
}

/* Sample rate over half a second, 0 if the SSI has no clock */
static unsigned int measure_rate(void)
{
    /* Start at a tick */
    stage_wait_button(1);
    unsigned long frames = pcm_ypr0n_stats.frames;
    long tick = current_tick;
    long ticks;

    while ((ticks = current_tick - tick) < HZ / 2)
        stage_wait_button(1);

    return (pcm_ypr0n_stats.frames - frames) * HZ / ticks;
}

static void set_volume(int vol)
{
    audiohw_set_volume(vol, vol);
    con_printf("volume %d dB\n", vol / 10);
}

/* Play for a while (0: until Power). False if Power was pressed. */
static bool tone_run(int ticks, int *vol)
{
    long end = current_tick + ticks;

    while (ticks == 0 || TIME_BEFORE(current_tick, end))
    {
        int button = stage_wait_button(HZ / 10);

        if (button & BUTTON_POWER)
            return false;
        if ((button & BUTTON_UP) && *vol < VOL_MAX)
            set_volume(*vol += VOL_STEP);
        if ((button & BUTTON_DOWN) && *vol > VOL_MIN)
            set_volume(*vol -= VOL_STEP);

        con_status(CON_LINES - 1, "%lu s, %lu gaps",
                   pcm_ypr0n_stats.frames / 44100, pcm_ypr0n_stats.underruns);
    }

    return true;
}

int stage_audio(void)
{
    int vol = VOL_START;
    int button;

    con_clear();
    if (!pmu_identified())
    {
        con_printf("The power chip is not recognised, so\n"
                   "the volume can't be set: no sound.\n");
        return -1;
    }
    con_printf("SOUND TEST\n\nheadphones not on your ears yet\n\n"
               "Lay them on the table. A quiet tone\n"
               "comes: left, right, both.\n\n"
               "Up/Down: volume, with a low limit\n"
               "Power:   mute and stop\n\n"
               "Middle: start   Power: back\n\n");

    do
        button = stage_wait_button(TIMEOUT_BLOCK);
    while (!(button & (BUTTON_SELECT | BUTTON_POWER)));
    if (button & BUTTON_POWER)
        return -1;

    if (!codec_as_linux_left_it())
        con_printf("There may be no sound.\n");

    /* Muted by the pin from here on */
    builtin_pcm_sink.ops.init();
    con_printf("clock select %08lx divider %08lx\n",
               (unsigned long)CCM_CSCMR1, (unsigned long)CCM_CS2CDR);

    /* Silence, so that the codec gets its clock before it is switched on */
    pcm_ypr0n_stats.frames = pcm_ypr0n_stats.underruns = 0;
    tone_start();
    unsigned int rate = measure_rate();
    con_printf("sample rate %u, should be 44100\n", rate);

    /* The end of the measurement is one tick (2%) uncertain */
    if (rate < 42500 || rate > 45800)
    {
        con_printf("%s\n", rate ? "Wrong audio clock." :
                                "Nothing is sent. No audio clock?");
        tone_stop();
        audio_ypr0n_close();
        return -1;
    }

    set_volume(vol);
    builtin_pcm_sink.ops.postinit();

    con_printf("LEFT\n");
    tone_sides(true, false);
    bool on = tone_run(HZ * 3, &vol);
    if (on)
    {
        con_printf("RIGHT\n");
        tone_sides(false, true);
        on = tone_run(HZ * 3, &vol);
    }
    if (on)
    {
        con_printf("BOTH. Up/Down, Power ends\n");
        tone_sides(true, true);
        tone_run(0, &vol);
    }

    /* Fade out, mute, then stop */
    tone_sides(false, false);
    sleep(HZ / 2);
    audio_ypr0n_mute(true);
    tone_stop();
    audio_ypr0n_close();

    con_printf("muted. %lu gaps\n", pcm_ypr0n_stats.underruns);
    return pcm_ypr0n_stats.underruns ? -1 : 0;
}

#endif /* BOOTLOADER */
