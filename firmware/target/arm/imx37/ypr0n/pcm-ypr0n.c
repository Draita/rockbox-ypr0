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
#include "imx37.h"
#include "tzic-imx37.h"
#include "pcm-internal.h"
#include "pcm_sink.h"
#include "pcm-ypr0n.h"

/* SSI2, FIFO 0, sends I2S to the AS3543 and makes bit and frame clock. All
 * values as the player's kernel ends up with for 16 bit stereo (functions at
 * 0xc018264c to 0xc0183000). */
#define SSI(o)              REG32(SSI2_BASE_ADDR + (o))
#define SSI_STX0            SSI(0x00)
#define SSI_SCR             SSI(0x10)
#define SSI_SISR            SSI(0x14)
#define SSI_SIER            SSI(0x18)
#define SSI_STCR            SSI(0x1c)
#define SSI_SRCR            SSI(0x20)
#define SSI_STCCR           SSI(0x24)
#define SSI_SRCCR           SSI(0x28)
#define SSI_SFCSR           SSI(0x2c)
#define SSI_STMSK           SSI(0x48)
#define SSI_SRMSK           SSI(0x4c)

/* I2S master, synchronous, network mode */
#define SCR_OFF             0x38
#define SCR_SSIEN           (1 << 0)
#define SCR_TE              (1 << 1)

#define SISR_TUE0           (1 << 8)    /* ran dry; write 1 to clear */
#define SISR_ERRORS         0x500       /* and receiver overrun, as kernel */
#define SIER_TFE0           (1 << 0)    /* FIFO has room */
#define SIER_TIE            (1 << 19)
#define SIER_TDMAE          (1 << 20)

/* Bit clock = 11.2896 MHz / 4 = 64 * 44100. The kernel does not write DIV2
 * (bit 18), it relies on the reset value. */
#define STCCR_VALUE         0x4e100     /* DIV2, 16 bits, 2 slots, PM 0 */
#define SRCCR_VALUE         0x40100

/* Words. The i.MX31 has 8, no kernel here depends on more. */
#define FIFO_SIZE           8u

static const unsigned long sample_rates[] = { 44100 };

volatile struct pcm_ypr0n_stats pcm_ypr0n_stats;

static volatile bool playing;
static volatile int locked;
/* The interrupt needed a new buffer while the callback was locked out */
static volatile bool callback_pending;

static inline unsigned int fifo_level(void)
{
    return (SSI_SFCSR >> 8) & 0xf;
}

/* Switching the SSI off empties its FIFO. The next word sent is a left one:
 * after running dry the SSI would put it in whatever slot comes next (i.MX31
 * erratum TLSbo61214). */
static void tx_reset(void)
{
    SSI_SCR = SCR_OFF;
    SSI_SISR = SISR_ERRORS;
    SSI_SCR = SCR_OFF | SCR_SSIEN;
}

static void tx_go(void)
{
    SSI_SCR = SCR_OFF | SCR_SSIEN | SCR_TE;
}

/* Let the SSI send what it has: it reports running dry after the last bit.
 * 8 words take 91 us. */
static void tx_drain(void)
{
    if (!(SSI_SCR & SCR_TE))
        return;

    SSI_SISR = SISR_TUE0;
    for (int i = 0; i < 300 && !(SSI_SISR & SISR_TUE0); i++)
        udelay(1);
}

#ifndef PCM_YPR0N_SDMA

static const uint16_t *next_word;
static size_t words_left;

/* Fill the FIFO from the current buffer, whole frames only */
static void fifo_fill(void)
{
    if (!words_left)
        return;

    if ((SSI_SCR & SCR_TE) && (SSI_SISR & SISR_TUE0))
    {
        pcm_ypr0n_stats.underruns++;
        tx_reset();
    }

    size_t words = (FIFO_SIZE - MIN(fifo_level(), FIFO_SIZE)) & ~1u;
    words = MIN(words, words_left);
    words_left -= words;
    pcm_ypr0n_stats.frames += words / 2;

    while (words--)
        SSI_STX0 = *next_word++;

    tx_go();
}

#ifdef HAVE_ADJUSTABLE_CPU_FREQ
bool pcm_ypr0n_can_wait(void)
{
    return !words_left || words_left > 4 * FIFO_SIZE;   /* 0.36 ms */
}

void pcm_ypr0n_feed(void)
{
    fifo_fill();
}
#endif

/* Keep the SSI going. The interrupt is either not enabled or running us. */
static void tx_service(void)
{
    fifo_fill();

    while (!words_left)
    {
        if (locked)
        {
            /* unlock calls us again, silence the interrupt until then */
            SSI_SIER = 0;
            callback_pending = true;
            return;
        }

        const void *addr;
        size_t size;

        if (!pcm_play_dma_complete_callback(PCM_DMAST_OK, &addr, &size))
            return; /* and it has called sink_stop() */

        next_word = addr;
        words_left = size / 2;

        /* The status callback mixes the next buffer, that takes a while */
        fifo_fill();
        pcm_play_dma_status_callback(PCM_DMAST_STARTED);
        if (!playing)
            return;
        fifo_fill();
    }

    SSI_SIER = SIER_TIE | SIER_TFE0;
}

static void ssi_isr(void)
{
    if (playing)
        tx_service();
    else
        SSI_SIER = 0;
}

static void sink_play(const void *addr, size_t size)
{
    int old = disable_irq_save();

    SSI_SIER = 0;
    tx_reset();

    next_word = addr;
    words_left = size / 2;
    callback_pending = false;
    playing = true;
    tx_service();

    restore_irq(old);
}

static void sink_stop(void)
{
    int old = disable_irq_save();

    if (playing)
    {
        playing = false;
        callback_pending = false;
        words_left = 0;
        SSI_SIER = 0;
        tx_drain();
    }
    SSI_SCR = SCR_OFF;

    restore_irq(old);
}

static void feeder_init(void)
{
    tzic_enable_int(INT_SSI2, INT_PRIO_HIGH, ssi_isr);
}

static void callback_unlocked(void)
{
    tx_service();
}

#else /* PCM_YPR0N_SDMA */

#include "mmu-imx37.h"
#include "sdma-imx37.h"

/* As entry 31 of the kernel's table (0xc022e2d8) */
#define DMA_CHANNEL         31
#define DMA_PRIORITY        2
#define DMA_WML             4
/* The length field has 16 bits; whole frames */
#define DMA_MAX             0xfffc

static void dma_callback(void);

static struct buffer_descriptor dma_bd NOCACHEBSS_ATTR;
static struct channel_descriptor dma_cd =
{
    .bd_count  = 1,
    .callback  = dma_callback,
    .shp_addr  = SSI2_BASE_ADDR,
    .wml       = DMA_WML,
    .per_type  = SDMA_PER_SSI_SHP,
    .tran_type = SDMA_TRAN_EMI_2_PER,
    .event_id1 = SDMA_REQ_SSI2_TX1,
};

static uint32_t dma_addr;
static size_t dma_left;
static size_t dma_size;

/* Start with a FIFO full of silence, so that the SDMA is in time and the
 * first sample is a left one */
static void tx_start_silent(void)
{
    SSI_SIER = 0;
    tx_reset();
    for (unsigned int i = 0; i < FIFO_SIZE; i++)
        SSI_STX0 = 0;
    SSI_SIER = SIER_TDMAE;
    tx_go();
}

static void dma_next(void)
{
    if (SSI_SISR & SISR_TUE0)
    {
        /* It ran dry, left and right may have changed places */
        pcm_ypr0n_stats.underruns++;
        tx_drain();
        tx_start_silent();
    }

    dma_size = MIN(dma_left, DMA_MAX);
    dma_bd.buf_addr = dma_addr;
    dma_bd.mode = (struct mode_count)
        { .count = dma_size, .status = BD_DONE | BD_WRAP | BD_INTR,
          .command = TRANSFER_16BIT };
    dma_addr += dma_size;
    dma_left -= dma_size;
    sdma_channel_run(DMA_CHANNEL);
}

static void dma_buffer(const void *addr, size_t size)
{
    commit_dcache_range(addr, size);
    dma_addr = addr_virt_to_phys((uintptr_t)addr);
    dma_left = size;
    dma_next();
}

static void next_buffer(enum pcm_dma_status status)
{
    const void *addr;
    size_t size;

    if (pcm_play_dma_complete_callback(status, &addr, &size))
    {
        dma_buffer(addr, size);
        pcm_play_dma_status_callback(PCM_DMAST_STARTED);
    }
}

static void dma_callback(void)
{
    if (!playing)
        return;

    pcm_ypr0n_stats.frames += dma_size / 4;

    if (dma_left)
        dma_next();
    else if (locked)
        callback_pending = true;
    else
        next_buffer(dma_bd.mode.status & BD_RROR ? PCM_DMAST_ERR_DMA :
                                                   PCM_DMAST_OK);
}

static void sink_play(const void *addr, size_t size)
{
    sdma_channel_stop(DMA_CHANNEL);
    callback_pending = false;
    if (!sdma_channel_reset(DMA_CHANNEL))
        return;

    int old = disable_irq_save();
    playing = true;
    tx_start_silent();
    dma_buffer(addr, size);
    restore_irq(old);
}

static void sink_stop(void)
{
    if (playing)
    {
        playing = false;
        callback_pending = false;
        sdma_channel_stop(DMA_CHANNEL);
        SSI_SIER = 0;
        tx_drain();
    }
    SSI_SCR = SCR_OFF;
}

static void feeder_init(void)
{
    if (sdma_init() && sdma_channel_init(DMA_CHANNEL, &dma_cd, &dma_bd))
        sdma_channel_set_priority(DMA_CHANNEL, DMA_PRIORITY);
}

static void callback_unlocked(void)
{
    next_buffer(PCM_DMAST_OK);
}

#endif /* PCM_YPR0N_SDMA */

/* Locking keeps the callback out, the FIFO is still being filled */
static void sink_lock(void)
{
    ++locked;
}

static void sink_unlock(void)
{
    if (--locked == 0 && playing)
    {
        int old = disable_irq_save();
        bool pending = callback_pending;
        callback_pending = false;
        restore_irq(old);

        /* If so the interrupt is off, or no DMA is running */
        if (pending)
            callback_unlocked();
    }
}

static void sink_set_freq(uint16_t freq)
{
    /* 44.1 kHz only. The other clock Linux uses, 24 MHz, would make 46.9 kHz
     * out of 48. */
    (void)freq;
}

static void sink_init(void)
{
    audio_ypr0n_init();

    SSI_SCR = 0;
    SSI_SFCSR = 0x00640064; /* ask for more when 4 words are free */
    SSI_SIER = 0;
    SSI_STCR = 0x26d;       /* standard I2S, clocks are outputs */
    SSI_SRCR = 0x20d;
    SSI_SCR = SCR_OFF;
    SSI_STMSK = 0xfffffffc; /* use slots 0 and 1 */
    SSI_SRMSK = 0xfffffffc;
    SSI_SRCCR = SRCCR_VALUE;
    SSI_STCR = 0x2ed;       /* with FIFO */
    SSI_STCCR = STCCR_VALUE;

    feeder_init();
    audiohw_preinit();
}

static void sink_postinit(void)
{
    audiohw_postinit();
    audio_ypr0n_mute(false);
}

#ifdef HAVE_PCM_DMA_ADDRESS
void *pcm_dma_addr(void *addr)
{
    return addr;
}
#endif

struct pcm_sink builtin_pcm_sink =
{
    .caps =
    {
        .samprs       = sample_rates,
        .num_samprs   = ARRAYLEN(sample_rates),
        .default_freq = 0,
        .volume_type  = PCM_NATIVE_VOLUME_TYPE,
    },
    .ops =
    {
        .init     = sink_init,
        .postinit = sink_postinit,
        .set_freq = sink_set_freq,
        .lock     = sink_lock,
        .unlock   = sink_unlock,
        .play     = sink_play,
        .stop     = sink_stop,
    },
};
