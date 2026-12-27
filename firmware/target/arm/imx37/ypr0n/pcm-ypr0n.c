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
#include "ramlog.h"
#include "sleep-imx37.h"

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

static const uint16_t *next_word;
static size_t words_left;

/* For the log: what a listener would hear as stutter */
static unsigned long log_frames, log_underruns;
static uint32_t last_served;

static void log_start(void)
{
    log_frames = pcm_ypr0n_stats.frames;
    log_underruns = pcm_ypr0n_stats.underruns;
    pcm_ypr0n_stats.longest = 0;
    last_served = 0;
}

/* Not for each click of a button */
static void log_end(const char *who)
{
    unsigned long seconds = (pcm_ypr0n_stats.frames - log_frames) / 44100;

    if (seconds >= 10)
        ramlog_printf("sound: %lu s by the %s, ran dry %lu times, "
                      "longest wait %lu us", seconds, who,
                      pcm_ypr0n_stats.underruns - log_underruns,
                      pcm_ypr0n_stats.longest);
#if defined(YPR0N_IDLE_WFI_SAFE) || defined(YPR0N_DEBUG)
    if (seconds >= 10)
        imx37_idle_log();
#endif
}

/* So many us after the last time is fine */
static void log_served(uint32_t fine)
{
    uint32_t now = usec_timer(), wait = now - last_served;

    if (last_served && wait > fine && wait - fine > pcm_ypr0n_stats.longest)
        pcm_ypr0n_stats.longest = wait - fine;
    last_served = now ?: 1;
}

/* Fill the FIFO from the current buffer, whole frames only */
static void fifo_fill(void)
{
    if (!words_left)
        return;

    log_served(0);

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

#ifdef PCM_YPR0N_SDMA

#include "mmu-imx37.h"
#include "sdma-imx37.h"

/*
 * The SDMA feeds the SSI, the interrupt above only does if that goes wrong.
 *
 * As Samsung's kernel (entry 31 of its table, 0xc022e2d8): channel, priority,
 * request, 4 bytes at a time when 4 words of the FIFO are free, the script of
 * the ROM. It has two periods waiting at the start and adds one after each
 * (imx_pcm_trigger 0xc018217c, audio_dma_irq 0xc01822dc), so its interrupt may
 * be late. Rockbox only has the next buffer once this one has been read, and
 * the FIFO lasts 91 us. So each buffer goes in two parts: most of it from where
 * it is, then an interrupt, and the last TAIL_SIZE from a copy. While those
 * play the next buffer is put behind it.
 *
 * The descriptors as mxc_dma_set_config makes them (0xc003019c): with BD_CONT,
 * or the script stops after each one, and BD_EXTD, 12 bytes. The kernel has no
 * chain without them.
 */
#define DMA_CHANNEL         31
#define DMA_PRIORITY        2
#define DMA_WML             4
/* The length field has 16 bits; whole frames */
#define DMA_MAX             0xfffc
#define TAIL_SIZE           512         /* 128 frames, 2.9 ms */
#define DMA_MAX_DRY         3           /* then it isn't good enough */

static void dma_callback(void);

/* Two buffers of two parts */
static struct buffer_descriptor_extd dma_bd[4] NOCACHEBSS_ATTR;
#define DMA_STATUS          (BD_DONE | BD_CONT | BD_EXTD)
static uint32_t dma_tail[2][TAIL_SIZE / 4] NOCACHEBSS_ATTR;
static struct channel_descriptor dma_cd =
{
    .bd_count  = ARRAYLEN(dma_bd),
    .callback  = dma_callback,
    .shp_addr  = SSI2_BASE_ADDR,
    .wml       = DMA_WML,
    .per_type  = SDMA_PER_SSI_SHP,
    .tran_type = SDMA_TRAN_EMI_2_PER,
    .event_id1 = SDMA_REQ_SSI2_TX1,
};

static bool dma_on;                 /* false: the interrupt does it */
static bool dma_ready;              /* its channel is set up */
static unsigned int dma_slot;       /* the next one to use, 0 or 1 */
static const char *dma_piece;       /* the last one given to the SDMA */
static size_t dma_piece_size;       /* 0 when it has been read */
static size_t dma_left;             /* of the buffer, after that piece */
static long dma_deadline;
static int dma_dry;
static size_t dma_tail_size;        /* of the last piece */
static uint32_t dma_wait;           /* us until the next interrupt */
static bool dma_at_end;             /* the callback may have no more */

/* Start with a FIFO full of silence, so that the SDMA is in time and the
 * first sample is a left one */
static void tx_start_silent(void)
{
    SSI_SIER = 0;
    udelay(5);          /* for the 4 bytes it may be moving */
    tx_reset();
    for (unsigned int i = 0; i < FIFO_SIZE; i++)
        SSI_STX0 = 0;
    SSI_SIER = SIER_TDMAE;
    tx_go();
}

static void dma_next(void)
{
    const char *addr = dma_piece + dma_piece_size;
    size_t size = MIN(dma_left, DMA_MAX);
    size_t tail = MIN(size / 2, TAIL_SIZE) & ~3u;
    struct buffer_descriptor_extd *bd = &dma_bd[2 * dma_slot];
    uint32_t *copy = dma_tail[dma_slot];

    dma_piece = addr;
    dma_piece_size = size;
    dma_left -= size;

    memcpy(copy, addr + size - tail, tail);
    bd[1].bd.buf_addr = addr_virt_to_phys((uintptr_t)copy);
    bd[0].bd.buf_addr = addr_virt_to_phys((uintptr_t)addr);
    size -= tail;
    dma_wait = (dma_tail_size + size) / 4 * 10000 / 441;
    dma_tail_size = tail;
    if (!tail)          /* a single frame, and one of silence */
    {
        *copy = 0;
        tail = 4;
    }
    bd[1].bd.mode = (struct mode_count)
        { .count = tail, .status = DMA_STATUS | (dma_slot ? BD_WRAP : 0),
          .command = TRANSFER_16BIT };
    /* Last: the SDMA may be waiting for this one already */
    asm volatile ("mcr p15, 0, %0, c7, c10, 4" : : "r"(0));
    bd[0].bd.mode = (struct mode_count)
        { .count = size, .status = DMA_STATUS | BD_INTR,
          .command = TRANSFER_16BIT };
    asm volatile ("mcr p15, 0, %0, c7, c10, 4" : : "r"(0));

    dma_slot ^= 1;
    dma_deadline = current_tick + dma_piece_size / 4 * HZ / 44100 + HZ/20;
    sdma_channel_run(DMA_CHANNEL);
}

static void dma_buffer(const void *addr, size_t size)
{
    commit_dcache_range(addr, size);
    dma_piece = addr;
    dma_piece_size = 0;
    dma_left = size & ~3u;
    dma_next();
}

/* With interrupts off. The interrupt of the SSI goes on where the SDMA was, or
 * at the start of what it was reading if it stands still. */
static void dma_give_up(const char *why)
{
    dma_on = false;
    sdma_channel_stop(DMA_CHANNEL);
    ramlog_printf("sound: no DMA any more, %s", why);

    SSI_SIER = 0;
    if (!playing || callback_pending)
        return;
    udelay(5);
    tx_reset();
    next_word = (const void *)dma_piece;
    words_left = (dma_piece_size + dma_left) / 2;
    tx_service();
}

/* With interrupts off, when the last buffer has been read */
static void dma_next_buffer(void)
{
    const void *addr;
    size_t size;

    do
    {
        dma_at_end = true;
        bool more = pcm_play_dma_complete_callback(PCM_DMAST_OK, &addr, &size);
        dma_at_end = false;
        if (!more)
            return;     /* and it has called sink_stop() */
    }
    while (size < 4);

    dma_buffer(addr, size);
    pcm_play_dma_status_callback(PCM_DMAST_STARTED);
}

/* It ran dry: left and right may have changed places */
static bool dma_was_dry(void)
{
    if (!(SSI_SISR & SISR_TUE0))
        return false;

    pcm_ypr0n_stats.underruns++;
    tx_start_silent();
    return true;
}

/* Most of a buffer has been read, its tail is playing */
static void dma_callback(void)
{
    if (!playing || !dma_on || callback_pending)
        return;

    unsigned int status = dma_bd[2 * (dma_slot ^ 1)].bd.mode.status;
    if (status & BD_DONE)
        return;         /* one from before */

    if (status & BD_RROR)
    {
        dma_give_up("an error");
        return;
    }

    log_served(dma_wait);
    pcm_ypr0n_stats.frames += dma_piece_size / 4;
    dma_piece += dma_piece_size;
    dma_piece_size = 0;

    if (dma_was_dry())
    {
        ramlog_printf("sound: ran dry with DMA, %d", ++dma_dry);
        if (dma_dry >= DMA_MAX_DRY)
        {
            dma_give_up("too late");
            return;
        }
    }

    if (dma_left)
        dma_next();
    else if (locked)
        callback_pending = true;
    else
        dma_next_buffer();
}

/* From the tick: does it still move? */
static void dma_watch(void)
{
    int old = disable_irq_save();
    if (dma_on && playing && !callback_pending &&
        TIME_AFTER(current_tick, dma_deadline))
        dma_give_up("it stands still");
    restore_irq(old);
}

static bool dma_set_up(void)
{
    /* The USB interrupt starts the sound of the sound card */
    int old = disable_irq_save();
    /* audio_ypr0n_init() has given it access to the SSI */
    if (!dma_ready && sdma_init() &&
        sdma_channel_init(DMA_CHANNEL, &dma_cd, &dma_bd[0].bd))
    {
        sdma_channel_set_priority(DMA_CHANNEL, DMA_PRIORITY);
        dma_ready = true;
    }
    restore_irq(old);
    return dma_ready;
}

bool pcm_ypr0n_dma_off(void)
{
    if (playing)
        return false;
    if (dma_ready)
        sdma_channel_close(DMA_CHANNEL);
    dma_ready = false;
    return sdma_close();
}

static bool dma_play(const void *addr, size_t size)
{
    if (!dma_on)
        return false;

    int old = disable_irq_save();
    playing = false;
    callback_pending = false;
    words_left = 0;
    sdma_channel_stop(DMA_CHANNEL);
    restore_irq(old);

    bool good = dma_set_up() && sdma_channel_reset(DMA_CHANNEL);

    old = disable_irq_save();
    if (!good)
        dma_give_up("it doesn't start");
    else
    {
        dma_slot = 0;
        dma_tail_size = 0;
        log_start();
        playing = true;
        tx_start_silent();
        dma_buffer(addr, size);
    }
    restore_irq(old);
    return good;
}

static void dma_stop(void)
{
    int old = disable_irq_save();

    if (playing)
    {
        playing = false;
        callback_pending = false;
        /* At the end of a track its last tail is still playing */
        for (int i = 0; dma_at_end && i < 2000 &&
             (dma_bd[2 * (dma_slot ^ 1) + 1].bd.mode.status & BD_DONE); i++)
            udelay(1);
        sdma_channel_stop(DMA_CHANNEL);
        SSI_SIER = 0;
        tx_drain();
        log_end("SDMA");
    }
    SSI_SCR = SCR_OFF;

    restore_irq(old);
}

static void dma_init(void)
{
    dma_on = dma_set_up();
    ramlog_puts(dma_on ? "sound: DMA" : "sound: no DMA");
    if (!dma_on)
        return;
    tick_add_task(dma_watch);
}

#endif /* PCM_YPR0N_SDMA */

static void sink_play(const void *addr, size_t size)
{
#ifdef PCM_YPR0N_SDMA
    if (dma_play(addr, size))
        return;
#endif
    int old = disable_irq_save();

    SSI_SIER = 0;
    tx_reset();

    next_word = addr;
    words_left = size / 2;
    callback_pending = false;
    playing = true;
    log_start();
    tx_service();

    restore_irq(old);
}

static void sink_stop(void)
{
#ifdef PCM_YPR0N_SDMA
    if (dma_on)
    {
        dma_stop();
        return;
    }
#endif
    int old = disable_irq_save();

    if (playing)
    {
        playing = false;
        callback_pending = false;
        words_left = 0;
        SSI_SIER = 0;
        tx_drain();
        log_end("CPU");
    }
    SSI_SCR = SCR_OFF;

    restore_irq(old);
}

static void feeder_init(void)
{
    tzic_enable_int(INT_SSI2, INT_PRIO_HIGH, ssi_isr);
#ifdef PCM_YPR0N_SDMA
    dma_init();
#endif
}

static void callback_unlocked(void)
{
#ifdef PCM_YPR0N_SDMA
    if (dma_on)
    {
        int old = disable_irq_save();
        dma_was_dry();          /* somebody held the lock, not its fault */
        dma_next_buffer();
        restore_irq(old);
        return;
    }
#endif
    tx_service();
}

bool pcm_ypr0n_by_cpu(void)
{
#ifdef PCM_YPR0N_SDMA
    if (dma_on)
        return false;
#endif
    return playing;
}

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
