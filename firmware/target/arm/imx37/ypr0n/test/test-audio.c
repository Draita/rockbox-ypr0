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
#ifdef BOOTLOADER

/** Stage 4 of the test program **/

#include "button.h"
#include "pcm-internal.h"
#include "pcm_sink.h"
#include "ascodec-target.h"
#include "console-ypr0n.h"
#include "ypr0n-stages.h"
#include "ramlog.h"

/* Tenths of a dB, one step of the chip at a time. The tone is 15 dB (RMS) below
 * full scale, about as loud as music at the same setting. The owner of the
 * player listens at -18 dB: it rises to that by itself. */
#define VOL_START           (-420)
#define VOL_NORMAL          (-180)
#define VOL_MIN             (-690)
#define VOL_MAX             (-120)
#define VOL_STEP            15
#define VOL_RISE_TIME       HZ  /* per step: 16 s in all */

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

/** What the hardware says, for the log **/

static void log_regs(const char *name, uint32_t base, const uint16_t *offset,
                     int count)
{
    char line[120];
    int len = 0;

    for (int i = 0; i < count; i++)
        len += snprintf(line + len, sizeof (line) - len, " %03x=%lx",
                        offset[i], (unsigned long)REG32(base + offset[i]));
    ramlog_printf("%s%s", name, line);
}

#define LOG_REGS(name, base, ...) do { \
        static const uint16_t offset[] = { __VA_ARGS__ }; \
        log_regs(name, base, offset, ARRAYLEN(offset)); } while (0)

static bool mute_pin_high(void)
{
    return gpio_read(2, 17);
}

/* Not the SSI's status register, the driver needs what it says. Without its
 * clock the SSI can't be read at all. */
static void log_sound(const char *when, bool ssi_clock)
{
    char line[80];
    int len = 0;

    ramlog_printf("-- %s: mute pin %s, plug %s", when,
                  mute_pin_high() ? "high" : "low",
                  headphones_inserted() ? "in" : "out");
    LOG_REGS("GPIO2", GPIO2_BASE_ADDR, 0x00, 0x04, 0x08);
    LOG_REGS("CCM", CCM_BASE_ADDR, 0x34, 0x44, 0x94, 0x9c);
    /* Mute pin, data out, data in, bit clock, frame clock, GPIO1_6 */
    LOG_REGS("pad mux", IOMUXC_BASE_ADDR,
             0x118, 0x124, 0x128, 0x12c, 0x130, 0x228);
    LOG_REGS("pad ctl", IOMUXC_BASE_ADDR,
             0x378, 0x384, 0x388, 0x38c, 0x390, 0x4ec);
    LOG_REGS("AUDMUX", AUDMUX_BASE_ADDR, 0x08, 0x0c, 0x20, 0x24);
    if (ssi_clock)
    {
        LOG_REGS("SSI2", SSI2_BASE_ADDR, 0x10, 0x18, 0x1c, 0x24, 0x2c, 0x48);
        ramlog_printf("frames %lu gaps %lu", pcm_ypr0n_stats.frames,
                      pcm_ypr0n_stats.underruns);
    }
    for (int reg = 0; reg < AS3514_NUM_AUDIO_REGS; reg++)
        len += snprintf(line + len, sizeof (line) - len, " %02x",
                        (unsigned)pmu_read(reg, 0) & 0xff);
    ramlog_printf("chip 00:%s", line);
}

/* How often the four pads of the codec are seen high. Something between none
 * and all of them moves. All or none proves nothing: a pad that belongs to
 * the AUDMUX may not be visible for the GPIO block. */
static void log_pads(void)
{
    int high[4] = { 0 };

    for (int n = 0; n < 2000; n++)
    {
        uint32_t pins = REG32(GPIO2_BASE_ADDR + 0x08) >> 20;
        for (int i = 0; i < 4; i++)
            high[i] += pins >> i & 1;
    }
    ramlog_printf("GPIO2_20-23 high in %d %d %d %d of 2000",
                  high[0], high[1], high[2], high[3]);
}

/* Frames that left the FIFO in a second of the timer, 0 if the SSI has no
 * clock. This says nothing about what is behind the SSI. */
static unsigned int measure_rate(void)
{
    unsigned long start = usec_timer(), us;
    unsigned long frames = pcm_ypr0n_stats.frames;

    while ((us = usec_timer() - start) < 1000000)
        stage_wait_button(1);
    frames = pcm_ypr0n_stats.frames - frames;
    ramlog_printf("%lu frames in %lu us", frames, us);

    return (uint64_t)frames * 1000000 / us;
}

static int volume;
static bool rising;

static void set_volume(int vol)
{
    volume = vol;
    audiohw_set_volume(vol, vol);
    ramlog_printf("volume %d.%d dB", vol / 10, -vol % 10);
}

/* Play for a while, or with 0 ticks until one of these buttons, which is
 * returned. Power always ends it. */
static int tone_run(int ticks, int buttons)
{
    long end = current_tick + ticks;
    long next_step = current_tick + VOL_RISE_TIME;

    while (ticks == 0 || TIME_BEFORE(current_tick, end))
    {
        int button = stage_wait_button(HZ / 10);

        if (button & (buttons | BUTTON_POWER))
            return button;
        if (button & (BUTTON_UP | BUTTON_DOWN))
            rising = false;
        if ((button & BUTTON_UP) && volume < VOL_MAX)
            set_volume(volume + VOL_STEP);
        if ((button & BUTTON_DOWN) && volume > VOL_MIN)
            set_volume(volume - VOL_STEP);

        if (rising && !TIME_BEFORE(current_tick, next_step))
        {
            if (volume < VOL_NORMAL)
                set_volume(volume + VOL_STEP);
            else
                rising = false;
            next_step = current_tick + VOL_RISE_TIME;
        }

        con_status(CON_LINES - 2, "Level %d.%d dB%s", volume / 10,
                   -volume % 10, rising ? ", getting louder" :
                   volume >= VOL_MAX ? ", the loudest here" : "");
        con_status(CON_LINES - 1, "Headphones: %s    %lu gaps",
                   headphones_inserted() ? "yes" : "NO",
                   pcm_ypr0n_stats.underruns);
    }

    return BUTTON_NONE;
}

int stage_audio(void)
{
    int button;
    bool heard = false, sides = false;

    con_clear();
    if (!pmu_identified())
    {
        con_printf("The power chip is not recognised, so\n"
                   "the volume can't be set: no sound.\n");
        return -1;
    }
    con_printf("SOUND TEST\n\n"
               "Plug in the headphones and keep them\n"
               "OFF your ears.\n\n"
               "A tone starts softly and gets louder\n"
               "by itself, to a normal music level.\n"
               "Hold one side near your ear. Put them\n"
               "on once you hear it.\n\n");
    con_printf("Up/Down: set the level yourself\n"
               "Power:   stop\n\n"
               "Headphones: %s\n\n"
               "Middle: start   Power: back\n\n",
               headphones_inserted() ? "yes" : "NO");

    do
        button = stage_wait_button(TIMEOUT_BLOCK);
    while (!(button & (BUTTON_SELECT | BUTTON_POWER)));
    if (button & BUTTON_POWER)
        return -1;

    con_clear();
    if (!codec_as_linux_left_it())
        con_printf("There may be no sound.\n");
    log_sound("before", false);

    /* Muted by the pin from here on */
    builtin_pcm_sink.ops.init();

    /* Silence, so that the codec gets its clock before it is switched on */
    pcm_ypr0n_stats.frames = pcm_ypr0n_stats.underruns = 0;
    tone_start();
    unsigned int rate = measure_rate();
    con_printf("sample rate %u, should be 44100\n", rate);
    log_sound("silence, muted", true);

    if (rate < 42500 || rate > 45800)
    {
        con_printf("%s\n", rate ? "Wrong audio clock." :
                                "Nothing is sent. No audio clock?");
        tone_stop();
        audio_ypr0n_close();
        return -1;
    }

    set_volume(VOL_START);
    builtin_pcm_sink.ops.postinit();
    bool unmuted = mute_pin_high();
    con_printf("Mute pin: %s\n", unmuted ? "high, sound is on" :
                                          "LOW, STILL MUTED");

    con_printf("\nBOTH SIDES play now, getting louder\n\n"
               "Middle: I hear it\n"
               "Back:   nothing, after 20 seconds\n");
    rising = true;
    tone_sides(true, true);
    sleep(HZ / 2);
    log_sound("tone", true);
    log_pads();
    button = tone_run(0, BUTTON_SELECT | BUTTON_BACK);
    log_sound("tone, end", true);

    rising = false;
    if (button & BUTTON_SELECT)
    {
        heard = true;
        con_printf("\nNow LEFT\n");
        tone_sides(true, false);
        button = tone_run(HZ * 4, 0);
        if (button == BUTTON_NONE)
        {
            con_printf("Now RIGHT\n");
            tone_sides(false, true);
            button = tone_run(HZ * 4, 0);
        }
        if (button == BUTTON_NONE)
        {
            con_printf("Was that left first, then right?\n"
                       "Middle: yes   Back: no\n");
            tone_sides(false, false);
            sides = tone_run(0, BUTTON_SELECT | BUTTON_BACK) &
                    BUTTON_SELECT;
        }
    }

    /* Fade out, mute, then stop */
    tone_sides(false, false);
    sleep(HZ / 2);
    audio_ypr0n_mute(true);
    tone_stop();
    audio_ypr0n_close();
    log_sound("after", true);

    con_clear();
    con_printf("SOUND TEST, RESULT\n\n"
               "Sound heard:     %s, at %d dB\n"
               "Left and right:  %s\n",
               heard ? "yes" : "NO", volume / 10,
               sides ? "good" : heard ? "NOT CONFIRMED" : "-");
    con_printf("Mute pin:        %s\n"
               "Headphones:      %s\n"
               "Sample rate:     %u\n"
               "Gaps:            %lu\n",
               unmuted ? "good" : "STAYED LOW",
               headphones_inserted() ? "yes" : "NO",
               rate, pcm_ypr0n_stats.underruns);
    return heard && sides && unmuted && !pcm_ypr0n_stats.underruns ? 0 : -1;
}

#endif /* BOOTLOADER */
