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
#include "lcd.h"
#include "lcd-target.h"
#include "imx37.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"
#include "ramlog.h"

/* IPUv3: DMA channel 23 fetches the frame, through DMFC and DP to the DC,
 * which feeds display interface 0. The values are the ones that Samsung's
 * kernel writes for its smd-qvga mode (ipu_probe, ipu_init_sync_panel
 * c014afe8 and the functions they call), names as in Freescale's ipu_regs.h.
 *
 * Mode: 240x320, left 8, right 6, hsync 12, upper 6, lower 6, vsync 4, so 266
 * clocks and 336 lines, at about 8 MHz and 90 pictures per second. */

#define IPU_CM(o)       REG32(IPU_CTRL_BASE_ADDR + 0x1e000000 + (o))
#define IPU_IDMAC(o)    REG32(IPU_CTRL_BASE_ADDR + 0x1e008000 + (o))
#define IPU_DI0(o)      REG32(IPU_CTRL_BASE_ADDR + 0x1e040000 + (o))
#define IPU_DC(o)       REG32(IPU_CTRL_BASE_ADDR + 0x1e058000 + (o))
#define IPU_DMFC(o)     REG32(IPU_CTRL_BASE_ADDR + 0x1e060000 + (o))
#define IPU_CPMEM(o)    REG32(IPU_CTRL_BASE_ADDR + 0x1f000000 + (o))
#define IPU_DP(o)       REG32(IPU_CTRL_BASE_ADDR + 0x1f040000 + (o))
#define IPU_DC_TMPL(o)  REG32(IPU_CTRL_BASE_ADDR + 0x1f080000 + (o))

#define IPU_CONF        IPU_CM(0x000)
#define   CONF_DISPLAY  0x660               /* DP, DI0, DC, DMFC */
#define IPU_INT_CTRL(n) IPU_CM(0x03c + ((n) - 1) * 4)
#define IPU_INT_STAT(n) IPU_CM(0x0e8 + ((n) - 1) * 4)
#define   INT15_DP_END  (1 << 3)            /* a picture went out */
#define   INT15_VSYNC   (1 << 14)
#define IPU_SRM_PRI2    IPU_CM(0x0a4)
#define IPU_DISP_GEN    IPU_CM(0x0c4)
#define   DI0_RELEASE   (1 << 24)
#define IPU_MEM_RST     IPU_CM(0x0dc)
#define IPU_GPR         IPU_CM(0x0e4)
#define IPU_CUR_BUF     IPU_CM(0x124)
#define IPU_BUF0_RDY    IPU_CM(0x140)
#define IPU_BUF1_RDY    IPU_CM(0x148)
#define IPU_DB_MODE     IPU_CM(0x150)
#define IDMAC_CHA_EN    IPU_IDMAC(0x004)
#define DP_COM_CONF     IPU_DP(0x000)
#define DC_CH5_CONF     IPU_DC(0x05c)
#define DI0_CLKGEN0     IPU_DI0(0x004)
#define CHANNEL         23
#define CHANNEL_BIT     (1u << CHANNEL)
#define CHANNEL_MEM(w)  IPU_CPMEM(CHANNEL * 64 + (w) * 4)

#define CCM_CBCDR2      REG32(CCM_BASE_ADDR + 0x18)
#define CCM_CBCDR(n)    REG32(CCM_BASE_ADDR + 0x14 + ((n) - 1) * 4)
#define CCM_CAMR        REG32(CCM_BASE_ADDR + 0x30)

#define PIXEL_CLOCK     8043000     /* 124319 ps in the kernel's mode */
#define H_TOTAL         266

/* The clocks that the kernel's ipu_clk needs, in its order */
static const uint8_t ipu_gates[] =
{
    CCM_GATE(5, 12), CCM_GATE(5, 4), CCM_GATE(0, 12), CG_IPU
};

static bool clocks_on;      /* we asked for them */
static int found_divider;   /* the one that Linux used, 0 = not seen */

static void ipu_clocks(bool on)
{
    if (on == clocks_on)
        return;
    clocks_on = on;

    /* It stays on when Linux had it on: then nothing changes, and the
     * handshake is left as it is too. See ccm_ipu_handshake() */
    bool was_on = ccm_gate_is_on(CG_IPU);
    for (unsigned int i = 0; i < ARRAYLEN(ipu_gates); i++)
        ccm_gate(ipu_gates[i], on);

    if (ccm_gate_is_on(CG_IPU) != was_on)
        ccm_ipu_handshake(on);
}

static unsigned int ipu_input_clock(void)
{
    /* The divider for the bus clocks follows CBCDR2's AHB divider; CAMR
     * chooses AXI A, B, C or the memory clock, with CBCDR3 to CBCDR6 */
    unsigned int main_bus = ccm_get_ahb() * (((CCM_CBCDR2 >> 10) & 7) + 1);
    int source = (CCM_CAMR >> 2) & 3;
    uint32_t div = CCM_CBCDR(3 + source);

    if (source == 3 && (div & 8))
        main_bus = ccm_get_ahb();
    return main_bus / ((div & 7) + 1);
}

int ipu_divider(void)
{
    if (found_divider)
        return found_divider;

    /* As the kernel, down and then up to an even number */
    int div = (ipu_input_clock() + PIXEL_CLOCK) / PIXEL_CLOCK;
    div += div & 1;
    return MIN(MAX(div, 2), 254);
}

/* Wait until bits in the interrupt status 15 come up, they are cleared first.
 * No interrupt handler involved. */
static bool wait_event(uint32_t bits, int limit_us)
{
    IPU_INT_STAT(15) = bits;
    for (; limit_us > 0; limit_us -= 10)
    {
        if (IPU_INT_STAT(15) & bits)
            return true;
        udelay(10);
    }
    return false;
}

/* Channel parameters: 240x320 (each - 1), 720 bytes per line, 24 bits, bursts
 * of 20 pixels, positions of red, green and blue. Words 8 and 9 hold the two
 * buffer addresses. */
static const uint32_t channel_mem[16] =
{
    [3] = 0xe0000800, [4] = 0x0004fc1d,
    [10] = 0x20e4c000, [11] = 0x1ff0b3c0, [12] = 0x000c4100,
};

/* Their addresses, 29 bits each. Kept here: on a real player this memory read
 * as 0 while Linux was showing a picture from it. With the channel off it must
 * be readable, the kernel changes word 10 by reading it (0xc0148318). */
static uint32_t buffers[2];

static void set_buffer(int n, uint32_t frame)
{
    buffers[n] = frame >> 3;
    CHANNEL_MEM(8) = buffers[0] | buffers[1] << 29;
    CHANNEL_MEM(9) = buffers[1] >> 3;
}

/* Does the channel memory hold this format? Not the buffer addresses. */
static bool format_is(const uint32_t *words)
{
    for (int i = 0; i < 16; i++)
    {
        if (i != 8 && i != 9 && CHANNEL_MEM(i) != (words ? words[i] : 0))
            return false;
    }
    return true;
}

static bool display_is_on(void)
{
    /* Without its clock the IPU doesn't answer, so look at that first */
    for (unsigned int i = 0; i < ARRAYLEN(ipu_gates); i++)
    {
        if (!ccm_gate_is_on(ipu_gates[i]))
            return false;
    }

    if ((IPU_CONF & CONF_DISPLAY) != CONF_DISPLAY ||
        !(IDMAC_CHA_EN & CHANNEL_BIT) || !(IPU_DISP_GEN & DI0_RELEASE))
        return false;

    int div = (DI0_CLKGEN0 >> 4) & 0xff;
    if (div >= 2 && !(DI0_CLKGEN0 & 0xf))
        found_divider = div;

    /* bit 0: a second picture on top */
    return !(DP_COM_CONF & 1) && wait_event(INT15_DP_END, 50000);
}

bool ipu_take_over(uint32_t frame, uint32_t shown)
{
    if (!display_is_on())
        return false;

    if (format_is(channel_mem))
    {
        buffers[0] = CHANNEL_MEM(8) & 0x1fffffff;
        buffers[1] = CHANNEL_MEM(8) >> 29 | (CHANNEL_MEM(9) & 0x03ffffff) << 3;
    }
    else if (shown && format_is(NULL))
        buffers[0] = buffers[1] = shown >> 3;
    else
        return false;
    ipu_clocks(true);

    /* Put our frame in the buffer that isn't shown and switch, as the
     * kernel's ipu_update_channel_buffer and ipu_select_buffer do; twice, so
     * that both are ours */
    for (int i = 0; i < 2; i++)
    {
        bool one_shown = IPU_CUR_BUF & CHANNEL_BIT;

        set_buffer(!one_shown, frame);
        if (one_shown)
            IPU_BUF0_RDY = CHANNEL_BIT;
        else
            IPU_BUF1_RDY = CHANNEL_BIT;

        int limit = 5000;
        while (!(IPU_CUR_BUF & CHANNEL_BIT) == !one_shown)
        {
            if (--limit == 0)
                return false;
            udelay(10);
        }
    }
    return true;
}

void ipu_stop(void)
{
    /* Without the clock on there is nothing to stop */
    if (!ccm_gate_is_on(CG_IPU))
        return;
    ipu_clocks(true);

    if (IDMAC_CHA_EN & CHANNEL_BIT)
    {
        /* Between two pictures, as the kernel's _ipu_dp_dc_disable. If the
         * event doesn't come it isn't sending, and can be stopped as well */
        wait_event(INT15_DP_END, 50000);
        DC_CH5_CONF &= ~0xe0;
        IPU_DISP_GEN &= ~DI0_RELEASE;
        wait_event(INT15_VSYNC, 50000);

        IDMAC_CHA_EN &= ~CHANNEL_BIT;
        IPU_CUR_BUF = CHANNEL_BIT;
        IPU_GPR = 0xf0000000; /* the ready bits are cleared by writing 1 now */
        IPU_BUF0_RDY = CHANNEL_BIT;
        IPU_BUF1_RDY = CHANNEL_BIT;
        IPU_GPR = 0;
    }

    IPU_DB_MODE &= ~CHANNEL_BIT;
    IPU_DC(0x64) = 0;
    IPU_DC(0x6c) = 0;
    IPU_DC(0x74) = 0;
    IPU_CONF &= ~CONF_DISPLAY;
    ipu_clocks(false);
}

static void setup_di0(void)
{
    uint32_t div = ipu_divider();

    /* Pixel clock */
    IPU_DI0(0x000) = 0;
    IPU_DI0(0x004) = div << 4;
    IPU_DI0(0x008) = (div - 2) << 17 | (div - 2);
    /* Data and its enable signal, one word per `div` clocks */
    IPU_DI0(0x058) = (div - 1) << 24 | (div - 1) << 16 | 0x300;
    IPU_DI0(0x118) = div << 17;

    /* Counter 1: lines. 2: hsync, which is shifted by 320 pixels; from 13 on
     * the shift is too large for its field and runs into the next one. The
     * kernel writes exactly this, so do the same. */
    IPU_DI0(0x00c) = 0x08490000;
    IPU_DI0(0x030) = 0x10000000;
    IPU_DI0(0x010) = (H_TOTAL - 1) << 19 | 0x10001 | (div * 320) << 3;
    IPU_DI0(0x034) = 0x10000000 | (div * 24) << 16;
    /* 3: vsync. 4 and 5: the visible lines and pixels */
    IPU_DI0(0x014) = 0x0a7a0000;
    IPU_DI0(0x038) = 0x30082000;
    IPU_DI0(0x170) = 0x0000014f;
    IPU_DI0(0x018) = 0x00030033;
    IPU_DI0(0x03c) = 0x08000000;
    IPU_DI0(0x01c) = 0x000100a1;
    IPU_DI0(0x040) = 0x0a000000;
    IPU_DI0(0x020) = 0x00090011;
    IPU_DI0(0x044) = 0x04000000;
    IPU_DI0(0x148) = 0;
    IPU_DI0(0x14c) = 0x01400000;
    IPU_DI0(0x150) = 0x008000f0;

    /* DC program: new line, end of line, new pixel */
    IPU_DC_TMPL(0x10) = 0x00010885;
    IPU_DC_TMPL(0x14) = 0x00000380;
    IPU_DC_TMPL(0x18) = 0x00010845;
    IPU_DC_TMPL(0x1c) = 0x00000380;
    IPU_DC_TMPL(0x20) = 0x00010805;
    IPU_DC_TMPL(0x24) = 0x00000380;

    IPU_DI0(0x000) = 0x06000000;
    IPU_DI0(0x054) = 0x00004000;
    IPU_DI0(0x164) = 0;
    IPU_DC(0xe8) = LCD_WIDTH;
}

bool ipu_start(uint32_t frame)
{
    display_is_on(); /* learns Linux's divider */
    ipu_stop();
    ipu_clocks(true);

    /* No interrupts from here, events are polled */
    for (int i = 1; i <= 15; i++)
        IPU_INT_CTRL(i) = 0;

    /* As ipu_probe: clear all its memories */
    IPU_MEM_RST = 0x807fffff;
    for (int limit = 10000; IPU_MEM_RST & 0x80000000; limit--)
    {
        if (limit == 0)
        {
            ipu_clocks(false);
            return false;
        }
        udelay(1);
    }

    /* Which bits of a pixel go to which pins */
    IPU_DC(0x108) = 0x14830820;
    IPU_DC(0x10c) = 0x000020e6;
    IPU_DC(0x144) = 0x0fff07ff;
    IPU_DC(0x148) = 0x05fc17ff;
    IPU_DC(0x14c) = 0x11fc0bfc;
    IPU_DC(0x150) = 0x17ff0fff;
    IPU_DC(0x154) = 0x000007ff;

    /* FIFO, priorities */
    IPU_DMFC(0x1c) = 0x00000002;
    IPU_DMFC(0x04) = 0x00000090;
    IPU_DMFC(0x08) = 0x20202000;
    IPU_DMFC(0x0c) = 0x1f1e9c9a;
    IPU_IDMAC(0x14) = 0x18800000;
    IPU_DISP_GEN = 0x00600000;
    IPU_CM(0x0e0) = (IPU_CM(0x0e0) & ~0x3f80) | 0x1000;

    /* DP: only the background, no colour conversion */
    IPU_DP(0x04) = 0x80000000;
    DP_COM_CONF = 0x00000004;
    IPU_SRM_PRI2 |= 8;

    /* DC channel 5: the program to run at each event */
    IPU_DC(0x64) = 0x02030000;
    IPU_DC(0x68) = 0;
    IPU_DC(0x6c) = 0x00000302;
    IPU_DC(0x70) = 0;
    IPU_DC(0x74) = 0x00000401;
    DC_CH5_CONF = 0x00000002;
    IPU_DC(0x60) = 0;
    IPU_DC(0xd4) = 0x00000084;
    IPU_CONF = CONF_DISPLAY;

    setup_di0();

    for (int i = 0; i < 16; i++)
        CHANNEL_MEM(i) = channel_mem[i];
    set_buffer(0, frame);
    set_buffer(1, frame);
#ifdef BOOTLOADER
    ipu_log("own, channel still off");
#endif
    /* As the kernel (0xc0149698). The other bits are 3 on a real player */
    IPU_DMFC(0x14) &= ~(1 << 20);

    /* Two buffers as in Linux, but both are this frame */
    IPU_DB_MODE |= CHANNEL_BIT;
    IPU_CUR_BUF = CHANNEL_BIT;
    IDMAC_CHA_EN |= CHANNEL_BIT;
    IPU_DC(0x1c) = 0x00000004;
    DC_CH5_CONF |= 0x80;
    IPU_DISP_GEN |= DI0_RELEASE;
    IPU_BUF0_RDY = CHANNEL_BIT;

    /* The pins that Linux sets. The data pins have no other function set by
     * anyone, they are the IPU's after a reset */
    iomux_set(PAD_DI1_PIN2, IOMUX_ALT0, IOMUX_KEEP);
    iomux_set(PAD_DI1_PIN3, IOMUX_ALT0, IOMUX_KEEP);
    iomux_set(PAD_DISP_CLK, IOMUX_ALT0, IOMUX_KEEP);

    if (wait_event(INT15_DP_END, 100000))
        return true;
    ipu_stop();
    return false;
}

#ifdef BOOTLOADER
/* Everything that says which picture is sent. Only reads. */
void ipu_log(const char *when)
{
    for (unsigned int i = 0; i < ARRAYLEN(ipu_gates); i++)
    {
        if (!ccm_gate_is_on(ipu_gates[i]))
        {
            ramlog_printf("ipu (%s): no clock", when);
            return;
        }
    }

    ramlog_printf("ipu (%s): conf %lx gen %lx channels %lx double %lx "
                  "current %lx ready %lx %lx", when,
                  (unsigned long)IPU_CONF, (unsigned long)IPU_DISP_GEN,
                  (unsigned long)IDMAC_CHA_EN, (unsigned long)IPU_DB_MODE,
                  (unsigned long)IPU_CUR_BUF, (unsigned long)IPU_BUF0_RDY,
                  (unsigned long)IPU_BUF1_RDY);
    ramlog_printf(" dmfc %lx %lx dp %lx dc %lx di %lx %lx events %lx",
                  (unsigned long)IPU_DMFC(0x00), (unsigned long)IPU_DMFC(0x14),
                  (unsigned long)DP_COM_CONF, (unsigned long)DC_CH5_CONF,
                  (unsigned long)IPU_DI0(0x000), (unsigned long)DI0_CLKGEN0,
                  (unsigned long)IPU_INT_STAT(15));
    for (int i = 0; i < 16; i += 8)
        ramlog_printf(" mem%d %lx %lx %lx %lx %lx %lx %lx %lx", i,
                      (unsigned long)CHANNEL_MEM(i),
                      (unsigned long)CHANNEL_MEM(i + 1),
                      (unsigned long)CHANNEL_MEM(i + 2),
                      (unsigned long)CHANNEL_MEM(i + 3),
                      (unsigned long)CHANNEL_MEM(i + 4),
                      (unsigned long)CHANNEL_MEM(i + 5),
                      (unsigned long)CHANNEL_MEM(i + 6),
                      (unsigned long)CHANNEL_MEM(i + 7));
}
#endif

int ipu_count_frames(int ms, uint32_t *errors)
{
    static const uint8_t error_regs[] = { 5, 6, 9, 10 };
    int count = 0;

    for (unsigned int i = 0; i < ARRAYLEN(error_regs); i++)
        IPU_INT_STAT(error_regs[i]) = 0xffffffff;

    for (int left = ms * 100; left > 0; left--)
    {
        if (IPU_INT_STAT(15) & INT15_DP_END)
        {
            IPU_INT_STAT(15) = INT15_DP_END;
            count++;
        }
        udelay(10);
    }

    *errors = 0;
    for (unsigned int i = 0; i < ARRAYLEN(error_regs); i++)
        *errors |= IPU_INT_STAT(error_regs[i]);
    return count;
}
