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
#include <string.h>
#include "config.h"
#include "system.h"
#include "imx37.h"
#include "ccm-imx37.h"
#include "mmu-imx37.h"
#include "tzic-imx37.h"
#include "sdma-imx37.h"
#include "sdma-script-imx37.h"

/* After imx31/sdma-imx31.c by Michael Sevakis, which is based on Freescale's
 * BSP, with the values of the player's own kernel (sdma_init 0xc000c79c,
 * iapi_Init 0xc00331a0). */

#define SDMA_REG(o)         REG32(SDMA_BASE_ADDR + (o))
#define SDMA_MC0PTR         SDMA_REG(0x00)
#define SDMA_INTR           SDMA_REG(0x04)
#define SDMA_STOP_STAT      SDMA_REG(0x08)
#define SDMA_HSTART         SDMA_REG(0x0c)
#define SDMA_EVTOVR         SDMA_REG(0x10)
#define SDMA_DSPOVR         SDMA_REG(0x14)
#define SDMA_HOSTOVR        SDMA_REG(0x18)
#define SDMA_RESET          SDMA_REG(0x24)
#define SDMA_CONFIG         SDMA_REG(0x38)
#define SDMA_CONFIG_ACR     (1 << 4)
#define SDMA_CONFIG_CSM_DYNAMIC 3   /* saves only what changed */
#define SDMA_CHN0ADDR       SDMA_REG(0x5c)
#define SDMA_CHNPRI(n)      SDMA_REG(0x100 + 4 * (n))
/* Not at 0x80 as in the i.MX31, and 48 of them (kernel 0xc00311f8) */
#define SDMA_CHNENBL(n)     SDMA_REG(0x200 + 4 * (n))
#define SDMA_NUM_EVENTS     48

/* Channel 0 commands: 32 bit words to and from the SDMA's data memory */
#define C0_SETDM            0x01
#define C0_GETDM            0x02

#define CONTEXT_WORDS       32
#define CONTEXT_ADDR(ch)    (0x800 + CONTEXT_WORDS * (ch))
/* Words of a context: 0-1 state, 2-9 r0-r7, 10-23 DMA units, 24-31 scratch */
#define CTX_PC              0
#define CTX_EVENT_MASK2     2
#define CTX_EVENT_MASK1     3
#define CTX_SHP_ADDR        8
#define CTX_WML             9

/* Loading a context takes microseconds. By the clock as well: a round of
 * udelay(1) can take two. */
#define TIMEOUT_US          2000

/* Laid out for the script code: 16 bytes per channel */
struct channel_control_block
{
    volatile uint32_t curr_bd_ptr;  /* physical */
    volatile uint32_t base_bd_ptr;  /* physical */
    uint32_t unused;
    volatile uint32_t status;
};
#define CCB_ERROR           (1 << 28)
#define CCB_OPENED          (1 << 29)

static struct channel_control_block ccb_array[CH_NUM]
    NOCACHEBSS_ATTR __attribute__((aligned(16)));
static struct buffer_descriptor_extd c0_bd NOCACHEBSS_ATTR;
static uint32_t context_buf[CONTEXT_WORDS] NOCACHEBSS_ATTR;

static struct
{
    struct channel_descriptor *cd;
    struct buffer_descriptor *bd;
} channels[CH_NUM];

/* Channels with a callback */
static uint32_t enabled_ints;
static bool ready;

static uint32_t phys(const volatile void *p)
{
    return addr_virt_to_phys((uintptr_t)p);
}

static void sdma_isr(void)
{
    uint32_t pending = SDMA_INTR;

    SDMA_INTR = pending;
    pending &= enabled_ints;

    while (pending)
    {
        unsigned int channel = 31 - __builtin_clz(pending & -pending);
        pending &= pending - 1;
        channels[channel].cd->callback();
    }
}

static bool wait_clear(uint32_t offset, uint32_t mask)
{
    uint32_t start = GPTCNT;

    for (int i = 0; i < TIMEOUT_US && GPTCNT - start < TIMEOUT_US; i++)
    {
        if (!(SDMA_REG(offset) & mask))
            return true;
        udelay(1);
    }

    return !(SDMA_REG(offset) & mask);
}

static int script_pc(int per_type, int tran_type)
{
    switch (per_type)
    {
    case SDMA_PER_MEMORY:
        return tran_type == SDMA_TRAN_EMI_2_EMI ? AP_2_AP_ADDR : -1;
    case SDMA_PER_CSPI:
    case SDMA_PER_SSI:
        return tran_type == SDMA_TRAN_PER_2_EMI ? APP_2_MCU_ADDR :
               tran_type == SDMA_TRAN_EMI_2_PER ? MCU_2_APP_ADDR : -1;
    case SDMA_PER_SSI_SHP:
    case SDMA_PER_SDHC:
    case SDMA_PER_CSPI_SHP:
        return tran_type == SDMA_TRAN_PER_2_EMI ? SHP_2_MCU_ADDR :
               tran_type == SDMA_TRAN_EMI_2_PER ? MCU_2_SHP_ADDR : -1;
    default:
        return -1;
    }
}

static void set_bits(uint32_t offset, uint32_t bits, bool on)
{
    int old = disable_irq_save();
    uint32_t val = SDMA_REG(offset);
    SDMA_REG(offset) = on ? val | bits : val & ~bits;
    restore_irq(old);
}

/* A cleared override bit means: this one has to agree before the channel
 * runs. The kernel does the same in iapi_ChannelConfig. */
static void set_owner(unsigned int channel, bool host, bool event)
{
    set_bits(0x18, 1u << channel, !host);
    set_bits(0x10, 1u << channel, !event);
    set_bits(0x14, 1u << channel, true);
}

static bool channel_open(unsigned int channel)
{
    return channel > 0 && channel < CH_NUM && channels[channel].cd != NULL;
}

/* Run a channel 0 command. There is one descriptor for all: with interrupts
 * off, once more than one channel is in use. */
static bool channel0(int command, uint32_t buf, uint32_t start, int count)
{
    c0_bd.buf_addr_ext = start;
    c0_bd.bd.buf_addr = buf;
    c0_bd.bd.mode = (struct mode_count)
        { .count = count, .status = BD_DONE | BD_WRAP | BD_EXTD,
          .command = command };

    SDMA_HSTART = 1;
    return wait_clear(0x08, 1);
}

bool sdma_write_words(const uint32_t *buf, uint32_t start, int count)
{
    if (!ready)
        return false;

    commit_dcache_range(buf, count * 4);
    return channel0(C0_SETDM, phys(buf), start, count);
}

/* buf must be aligned to a cache line and fill whole ones, or be uncached */
bool sdma_read_words(uint32_t *buf, uint32_t start, int count)
{
    if (!ready)
        return false;

    discard_dcache_range(buf, count * 4);
    return channel0(C0_GETDM, phys(buf), start, count);
}

static bool load_channel(unsigned int channel)
{
    struct channel_descriptor *cd = channels[channel].cd;
    int pc = script_pc(cd->per_type, cd->tran_type);

    if (pc < 0)
        return false;

    memset(context_buf, 0, sizeof (context_buf));
    context_buf[CTX_PC] = pc;

    if (cd->per_type != SDMA_PER_MEMORY)
    {
        if (cd->event_id1 >= SDMA_NUM_EVENTS)
            return false;

        context_buf[cd->event_id1 < 32 ? CTX_EVENT_MASK1 : CTX_EVENT_MASK2] =
            1u << (cd->event_id1 & 31);
        context_buf[CTX_SHP_ADDR] = cd->shp_addr;
        context_buf[CTX_WML] = cd->wml;
    }
    else
        context_buf[CTX_WML] = DRAM_BASE;

    if (!channel0(C0_SETDM, phys(context_buf), CONTEXT_ADDR(channel),
                  CONTEXT_WORDS))
        return false;

    ccb_array[channel].curr_bd_ptr = ccb_array[channel].base_bd_ptr;
    ccb_array[channel].status = CCB_OPENED;

    if (!cd->is_setup)
    {
        bool event = cd->per_type != SDMA_PER_MEMORY;

        set_owner(channel, true, event);
        if (event)
            set_bits(0x200 + 4 * cd->event_id1, 1u << channel, true);
        cd->is_setup = 1;
    }

    return true;
}

/* The USB interrupt starts the sound of the sound card, and may come while a
 * thread sets up the card's channel. Both use context_buf and c0_bd. */
static bool setup_channel(unsigned int channel)
{
    int old = disable_irq_save();
    bool good = load_channel(channel);
    restore_irq(old);
    return good;
}

bool sdma_init(void)
{
    if (ready)
        return true;

    ccm_gate(CG_SDMA, true);
    ccm_gate(CG_SPBA, true);

    SDMA_STOP_STAT = 0xffffffff;
    SDMA_RESET = 1;
    if (!wait_clear(0x24, 1))
        return false;

    for (int i = 0; i < SDMA_NUM_EVENTS; i++)
        SDMA_CHNENBL(i) = 0;
    for (int i = 0; i < CH_NUM; i++)
        SDMA_CHNPRI(i) = 0;

    SDMA_INTR = 0xffffffff;

    /* Nobody owns any channel yet */
    SDMA_HOSTOVR = 0xffffffff;
    SDMA_DSPOVR = 0xffffffff;
    SDMA_EVTOVR = 0xffffffff;

    /* 32 word contexts, ROM boot code, as the kernel */
    SDMA_CHN0ADDR = 0x4050;
    /* The SDMA core runs at the AHB clock only if that is at least twice the
     * IPG clock. Static context switches, as the kernel (flags at 0xc022f2e4
     * are 0). */
    SDMA_CONFIG = ccm_get_ahb() / ccm_get_ipg() < 2 ? SDMA_CONFIG_ACR : 0;
#ifdef PCM_YPR0N_SDMA
    /* But dynamic ones once it runs (0xc003327c; it reads 3 then) */
    SDMA_CONFIG |= SDMA_CONFIG_CSM_DYNAMIC;
#endif

    memset(ccb_array, 0, sizeof (ccb_array));
    ccb_array[0].status = CCB_OPENED;
    ccb_array[0].curr_bd_ptr = phys(&c0_bd);
    ccb_array[0].base_bd_ptr = phys(&c0_bd);
    SDMA_MC0PTR = phys(ccb_array);

    set_owner(0, true, false);
    SDMA_CHNPRI(0) = 7;

    tzic_enable_int(INT_SDMA, INT_PRIO_HIGH, sdma_isr);
    ready = true;
    return true;
}

bool sdma_close(void)
{
    if (!ready)
        return true;
    for (int i = 1; i < CH_NUM; i++)
        if (channels[i].cd)
            return false;

    int old = disable_irq_save();
    tzic_disable_int(INT_SDMA);
    SDMA_STOP_STAT = 0xffffffff;
    SDMA_RESET = 1;
    bool good = wait_clear(0x24, 1);
    ready = false;      /* the next sdma_init() tries again */
    if (good)
    {
        ccm_gate(CG_SPBA, false);
        ccm_gate(CG_SDMA, false);
    }
    restore_irq(old);
    return good;
}

/* Wait until a channel is done, false if it takes too long */
bool sdma_channel_wait_nonblocking(unsigned int channel)
{
    return channel < CH_NUM && wait_clear(0x08, 1u << channel);
}

void sdma_channel_set_priority(unsigned int channel, unsigned int priority)
{
    if (channel_open(channel) && priority <= MAX_CH_PRIORITY)
        SDMA_CHNPRI(channel) = priority;
}

/* Start of the script and first descriptor when it runs next */
bool sdma_channel_reset(unsigned int channel)
{
    return ready && channel_open(channel) && setup_channel(channel);
}

void sdma_channel_run(unsigned int channel)
{
    if (channel_open(channel))
        SDMA_HSTART = 1u << channel;
}

void sdma_channel_pause(unsigned int channel)
{
    if (channel_open(channel))
        SDMA_STOP_STAT = 1u << channel;
}

/* Cannot be resumed, needs sdma_channel_reset() */
bool sdma_channel_stop(unsigned int channel)
{
    if (!channel_open(channel))
        return false;

    uint32_t bit = 1u << channel;
    int old = disable_irq_save();
    uint32_t was_enabled = enabled_ints & bit;
    enabled_ints &= ~bit;
    restore_irq(old);

    struct buffer_descriptor *bd = channels[channel].bd;
    for (unsigned int i = 0; i < channels[channel].cd->bd_count; i++)
    {
        unsigned int status = bd->mode.status;
        bd->mode.status = status & ~BD_DONE;
        bd = (void *)((char *)bd +
                      (status & BD_EXTD ? sizeof (struct buffer_descriptor_extd)
                                        : sizeof (*bd)));
    }

    SDMA_STOP_STAT = bit;
    bool stopped = wait_clear(0x08, bit);

    /* A buffer may have finished in between, that is over now */
    old = disable_irq_save();
    SDMA_INTR = bit;
    enabled_ints |= was_enabled;
    restore_irq(old);

    return stopped;
}

bool sdma_channel_init(unsigned int channel, struct channel_descriptor *cd_p,
                       struct buffer_descriptor *base_bd_p)
{
    if (!ready || channel == 0 || channel >= CH_NUM || !cd_p || !base_bd_p ||
        channels[channel].cd)
        return false;

    channels[channel].cd = cd_p;
    channels[channel].bd = base_bd_p;
    ccb_array[channel].base_bd_ptr = phys(base_bd_p);
    cd_p->is_setup = 0;

    if (!setup_channel(channel))
    {
        channels[channel].cd = NULL;
        return false;
    }

    if (cd_p->callback)
    {
        int old = disable_irq_save();
        enabled_ints |= 1u << channel;
        restore_irq(old);
    }

    SDMA_CHNPRI(channel) = 1;
    return true;
}

void sdma_channel_close(unsigned int channel)
{
    if (!channel_open(channel))
        return;

    struct channel_descriptor *cd = channels[channel].cd;

    sdma_channel_stop(channel);

    int old = disable_irq_save();
    enabled_ints &= ~(1u << channel);
    restore_irq(old);

    /* First, or it could run once the overrides let it */
    SDMA_CHNPRI(channel) = 0;
    if (cd->per_type != SDMA_PER_MEMORY)
        set_bits(0x200 + 4 * cd->event_id1, 1u << channel, false);
    set_owner(channel, false, false);
    ccb_array[channel].status = 0;
    channels[channel].cd = NULL;
}

bool sdma_channel_is_error(unsigned int channel)
{
    return channel < CH_NUM && (ccb_array[channel].status & CCB_ERROR);
}
