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
#ifndef PCM_YPR0N_H
#define PCM_YPR0N_H

#include <stdbool.h>

/* The SSI plays from its interrupt, 22050 of them per second. Build with
 * -DPCM_YPR0N_SDMA to let the SDMA feed it: 43 interrupts per second. */

struct pcm_ypr0n_stats
{
    unsigned long frames;       /* handed to the SSI since the start */
    unsigned long underruns;    /* times the SSI ran dry while playing */
    unsigned long longest;      /* us: between two refills of its FIFO, 91 are
                                 * too long. With the SDMA: how late its
                                 * interrupt was served, 2900 are too long. */
};
extern volatile struct pcm_ypr0n_stats pcm_ypr0n_stats;

/* For cpufreq-imx37.c, which has interrupts off for 0.1 ms: is there enough in
 * the current buffer for that, and do what the interrupt does */
bool pcm_ypr0n_can_wait(void);
void pcm_ypr0n_feed(void);

/* The CPU fills the FIFO: it has something to do every 45 us */
bool pcm_ypr0n_by_cpu(void);

#ifdef PCM_YPR0N_SDMA
/* Nothing may play. The SDMA is as before its first use then, the next sound
 * sets it up again. False if that fails. */
bool pcm_ypr0n_dma_off(void);
#endif

/* audio-ypr0n.c: clocks, pads and signal routing. Leaves the headphones
 * muted. */
void audio_ypr0n_init(void);
/* The mute pin of the headphone output. Takes 100 to 150 ms. */
void audio_ypr0n_mute(bool mute);
/* Before power off: mute, then switch the codec off */
void audio_ypr0n_close(void);
/* The codec again after that, as at the start. The volume has to be set. */
void audio_ypr0n_reopen(void);
/* The radio's line input, if it is in use. Not from an interrupt. */
void audio_ypr0n_line_mute(bool mute);

#endif /* PCM_YPR0N_H */
