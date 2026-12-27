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
#include "../kernel-internal.h"
#include "button.h"
#include "adc.h"
#include "rtc.h"
#include "power.h"
#include "powermgmt.h"
#include "ascodec.h"
#include "string.h"
#include "imx37.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"
#include "i2c-imx37.h"
#include "ascodec-target.h"
#include "console-ypr0n.h"
#include "loader-info.h"
#include "ramlog.h"
#include "ypr0n-stages.h"

/* The test program: runs the one stage that the loader asks for, shows what
 * happened, and waits for the power button. See docs/YPR0-NATIVE.md. */

extern unsigned char _end[];
extern unsigned short battery_level_shutoff; /* powermgmt.h has it for Rockbox only */
void stage_hello(void) NORETURN_ATTR USED_ATTR;

/* After the reset MBoot waits 2 s for the power button and then switches off,
 * which would lose the log (MBoot 0xf4c) */
#define HOW_TO_RESTART  "Power = restart. When the screen goes\n" \
                        "dark, press Power again and hold it\n" \
                        "for 2 seconds.\n"

/* Seconds without a key until the player switches off */
#define STAGE_TIME      600

/* Text into the picture that Linux left on the screen: its display controller
 * goes on showing that memory. */
static bool use_loader_screen(bool mmu)
{
    const struct loader_info *info = loader_info_get();

    if (!info || !info->fb_addr || !(info->flags & LOADER_FLAG_FB))
        return false;

    int bpp = info->fb_bpp ? info->fb_bpp : 24;
    int stride = info->fb_stride ? (int)info->fb_stride : LCD_WIDTH * bpp / 8;
    uintptr_t start = info->fb_addr, end = start + stride * LCD_HEIGHT;

    /* Not over our own memory */
    if (start < IMAGE_BASE || end > UNCACHED_TOP || end <= start ||
        stride <= 0 || stride > 0x4000 || start < (uintptr_t)_end ||
        (start < RESERVED_END && end > RESERVED_START))
    {
        ramlog_printf("framebuffer %08lx not usable", (unsigned long)start);
        return false;
    }

    con_init((void *)(mmu ? start + NOCACHE_BASE : start), stride, bpp);
    con_clear();
    return true;
}

/** Stage 0: no MMU, no interrupts, no timer, nothing set up **/

static const struct { int button; const char *name; } names[] =
{
    { BUTTON_UP,     "up" },     { BUTTON_DOWN,  "down" },
    { BUTTON_LEFT,   "left" },   { BUTTON_RIGHT, "right" },
    { BUTTON_SELECT, "middle" }, { BUTTON_BACK,  "back" },
    { BUTTON_MENU,   "menu" },   { BUTTON_USER,  "user" },
    { BUTTON_POWER,  "power" },
};

static const char *button_name(int button)
{
    for (unsigned int i = 0; i < ARRAYLEN(names); i++)
        if (button & names[i].button)
            return names[i].name;
    return "-";
}

/* From crt0.S */
void stage_hello(void)
{
    uint32_t cpu, sctlr;
    unsigned int rounds = 0;
    int last = BUTTON_NONE;
    bool power_released = false;    /* one that is stuck doesn't count */

    wdt_require();
    wdt_feed();
    ramlog_init();
    con_init(NULL, 0, 0);
    use_loader_screen(false);

    asm volatile ("mrc p15, 0, %0, c0, c0, 0" : "=r"(cpu));
    asm volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));

    con_printf("Stage 0: running without Linux\n\n");
    con_printf("CPU %08lx, control %08lx\n",
               (unsigned long)cpu, (unsigned long)sctlr);
    con_printf("Battery %u mV (from the loader)\n",
               loader_info_get()->battery_mv);
    con_printf("Watchdog %04x\n\n", REG16(WDOG1_BASE_ADDR));
    ramlog_printf("CBCDR3 %lx",
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x1c));
    con_printf("Press some buttons.\n" HOW_TO_RESTART);

    /* Only for the end of the stage. The rounds are for a timer that stands
     * still: one takes at least a millisecond. */
    gpt_start();

    while (1)
    {
        /* The caches are off, so this is some milliseconds */
        for (volatile int i = 0; i < 20000; i++);
        /* Not for ever, for the battery's sake. The watchdog then restarts,
         * and MBoot switches off if nobody holds the power button. */
        if (usec_timer() < STAGE_TIME * 1000000u && rounds < STAGE_TIME * 1000)
            wdt_feed();

        int button = button_read_device();
        if (button != last)
        {
            con_printf("%s ", button_name(button));
            last = button;
        }
        con_status(CON_LINES - 1, "alive %u", ++rounds);

        if (!(button & BUTTON_POWER))
            power_released = true;
        else if (power_released)
        {
            con_printf("\nStage 0 ended with the power button\n");
            system_reboot();
        }
    }
}

/** Stage 1 **/

static int failures;

static void check(bool good, const char *what)
{
    con_printf("%s: %s\n", good ? "ok" : "BAD", what);
    if (!good)
        failures++;
}

static void test_caches(void)
{
    static uint32_t buf[1024] __attribute__((aligned(32)));
    volatile uint32_t *cached = buf, *uncached = UNCACHED_ADDR(cached);
    uint32_t sctlr;
    int bad = 0;

    asm volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    check((sctlr & 0x1805) == 0x1805, "MMU, caches, branch prediction");
    check(REG32(L2CC_BASE_ADDR + L2_CACHE_CTL_REG) & 1, "L2 cache on");

    for (int i = 0; i < 1024; i++)
        cached[i] = i * 0x01000193;
    commit_dcache_range(buf, sizeof (buf));
    for (int i = 0; i < 1024; i++)
        bad += uncached[i] != (uint32_t)i * 0x01000193;
    check(bad == 0, "written back to RAM");

    for (int i = 0; i < 1024; i++)
        uncached[i] = ~i;
    discard_dcache_range(buf, sizeof (buf));
    bad = 0;
    for (int i = 0; i < 1024; i++)
        bad += cached[i] != (uint32_t)~i;
    check(bad == 0, "read again from RAM");

    /* 1 MB behind the program, only read */
    volatile uint32_t *far = (uint32_t *)0x41000000;
    unsigned long start = usec_timer();
    for (int i = 0; i < 0x40000; i += 8)
        (void)far[i];
    unsigned long ram = usec_timer() - start;
    start = usec_timer();
    for (int n = 0; n < 64; n++)
        for (int i = 0; i < 0x1000; i += 8)
            (void)far[i];
    con_printf("1 MB: RAM %lu us, cache %lu us\n", ram, usec_timer() - start);
}

static void test_time(void)
{
    struct tm tm;
    int second;

    con_printf("PLL %u %u %u MHz\n", ccm_get_pll(1) / 1000000,
               ccm_get_pll(2) / 1000000, ccm_get_pll(3) / 1000000);
    con_printf("CPU %u AHB %u IPG %u MHz, perclk %u\n",
               ccm_get_arm() / 1000000, ccm_get_ahb() / 1000000,
               ccm_get_ipg() / 1000000, ccm_get_perclk());

    unsigned long start = usec_timer();
    long tick = current_tick;
    sleep(HZ);
    unsigned long us = usec_timer() - start;
    con_printf("100 ticks: %ld ticks, %lu us\n", current_tick - tick, us);
    check(us > 980000 && us < 1030000, "tick");

    /* The clock chip has its own crystal, so this checks the timer itself */
    rtc_read_datetime(&tm);
    con_printf("Clock %04d-%02d-%02d %02d:%02d:%02d\n", tm.tm_year + 1900,
               tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    second = tm.tm_sec;
    for (tick = current_tick; tm.tm_sec == second &&
                              TIME_BEFORE(current_tick, tick + 3*HZ); )
        rtc_read_datetime(&tm);
    second = tm.tm_sec;
    start = usec_timer();
    for (tick = current_tick; (tm.tm_sec + 60 - second) % 60 < 3 &&
                              TIME_BEFORE(current_tick, tick + 5*HZ); )
        rtc_read_datetime(&tm);
    us = usec_timer() - start;
    con_printf("3 s of the clock chip = %lu us\n", us);
    check(us > 2900000 && us < 3100000, "timer against the clock chip");
}

static void test_power_chip(void)
{
    int mv = adc_read(ADC_BATTERY) * ADC_BATTERY_MV;
    const struct loader_info *info = loader_info_get();

    con_printf("Power chip: register 20 = %d, in Linux %d\n",
               pmu_id, pmu_id_expected);
    check(pmu_identified(), "power chip known, writes on");
    con_printf("Registers from 0:\n");
    for (int i = 0; i < 0x40; i++)
    {
        if (i % 8 == 0)
            con_printf("%s%02x:", i ? "\n" : "", i);
        if (i >= 0x17 && i <= 0x1c)
            con_printf(" --"); /* those have sub-registers */
        else
        {
            int value = pmu_read(i, 0);
            if (value < 0)
                con_printf(" ??");
            else
                con_printf(" %02x", value);
        }
    }
    con_printf("\nBattery %d mV (loader %u)\n", mv,
               info ? info->battery_mv : 0);
    check(mv > 3300 && mv < 4400, "battery");
    con_printf("Charger %s, headphones %s\n",
               power_input_status() ? "yes" : "no",
               headphones_inserted() ? "yes" : "no");
    check(pmu_refused == 0, "nothing forbidden was tried");
}

static int stage_core(void)
{
    test_caches();
    test_time();
    test_power_chip();

    con_printf("Buttons, 10 seconds:\n");
    long end = current_tick + 10*HZ;
    while (TIME_BEFORE(current_tick, end))
    {
        int button = stage_wait_button(HZ/2);
        if (button)
            con_printf("%s ", button_name(button));
    }
    con_printf("\n");

    return failures ? -failures : 0;
}

/** All stages from 1 **/

int stage_not_built(void)
{
    con_printf("This part is not in this build\n");
    return -1;
}

/* Every stage comes here while it waits: nobody there, or an empty battery,
 * ends it. One low reading can be the load of a moment. */
static void check_idle(bool key)
{
    static long last_key, next_check;
    static int low;

    if (key)
        last_key = current_tick;
    if (TIME_AFTER(current_tick, last_key + STAGE_TIME * HZ))
    {
        con_printf("\nNo key for 10 minutes: off\n");
        power_off();
    }

    if (TIME_BEFORE(current_tick, next_check))
        return;
    next_check = current_tick + 5*HZ;
    low = _battery_voltage() < battery_level_shutoff ? low + 1 : 0;
    if (low >= 3)
    {
        con_printf("\nBattery empty: off\n");
        power_off();
    }
}

int stage_wait_button(int ticks)
{
    long end = current_tick + ticks;

    while (1)
    {
        wdt_feed();
        check_idle(false);
        int wait = ticks < 0 ? HZ : MIN(end - current_tick, HZ);
        if (wait < 0)
            return BUTTON_NONE;
        long button = button_get_w_tmo(wait);
        if (button != BUTTON_NONE && !IS_SYSEVENT(button) &&
            !(button & (BUTTON_REL | BUTTON_REPEAT)))
        {
            check_idle(true);
            return button;
        }
        if (ticks >= 0 && !TIME_BEFORE(current_tick, end))
            return BUTTON_NONE;
    }
}

int main(void)
{
    static const struct { const char *name; int (*run)(void); } stages[] =
    {
        [STAGE_CORE]   = { "core",   stage_core },
        [STAGE_SCREEN] = { "screen", stage_screen },
        [STAGE_SD]     = { "sd",     stage_sd },
        [STAGE_AUDIO]  = { "audio",  stage_audio },
        [STAGE_SLEEP]  = { "sleep",  stage_sleep },
    };

    system_init();
    wdt_feed();
    use_loader_screen(true);

    const struct loader_info *info = loader_info_get();
    unsigned int stage = info ? info->stage : STAGE_CORE;
    if (stage < STAGE_CORE || stage > STAGE_SLEEP)
        stage = STAGE_CORE;
    con_printf("Stage %u: %s\n\n", stage, stages[stage].name);

    kernel_init();
    i2c_init();
    power_init();
    enable_irq();
    adc_init();
    button_init();

    if (!pmu_identified())
        con_printf("POWER CHIP NOT RECOGNISED (%d, %d)\n"
                   "Nothing will be written to it\n",
                   pmu_id, pmu_id_expected);

    /* Still held from starting this, or stuck? No stage should end by that. */
    for (int i = 0; i < 50 && (button_read_device() & BUTTON_POWER); i++)
    {
        if (i == 0)
            con_printf("Let go of the Power button\n");
        sleep(HZ/10);
    }
    button_clear_queue();

#ifdef YPR0N_USB_PROBE
    /* This build is only for that, whatever the loader asked for */
    con_printf("USB probe instead\n");
    int rc = stage_usb();
#elif defined(YPR0N_FLASH_PROBE)
    con_printf("Flash probe instead\n");
    int rc = stage_flash();
#elif defined(YPR0N_PIN_PROBE)
    con_printf("Voltage pin probe instead\n");
    int rc = stage_pin();
#else
    int rc = stages[stage].run();
#endif

    con_printf("\nStage %u %s (%d)\n" HOW_TO_RESTART, stage,
               rc == 0 ? "PASSED" : "FAILED", rc);
    while (stage_wait_button(TIMEOUT_BLOCK) != BUTTON_POWER);
    system_reboot();
    return 0;
}
