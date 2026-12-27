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
#include "backlight-target.h"
#include "button.h"
#include "ascodec.h"
#include "ascodec-target.h"
#include "imx37.h"
#include "ccm-imx37.h"
#include "gpio-imx37.h"
#include "pcm-ypr0n.h"
#include "ramlog.h"
#include "sleep-imx37.h"

/** Stage 5 of the test program **/
#ifdef BOOTLOADER
#include "backlight.h"
#include "lcd.h"
#include "lcd-target.h"
#include "powermgmt.h"
#include "console-ypr0n.h"
#include "../../../../../../bootloader/ypr0n-stages.h"

#define CLOCK_SECONDS   20  /* part 1: nobody presses anything */
#define POWER_SECONDS   45  /* part 2: at most */

/* Half of the RAM, from behind the program on */
#define TEST_RAM        ((uint32_t *)0x41000000)
#define TEST_WORDS      (0x02000000 / 4)
#define DIRTY_WORDS     (0x00010000 / 4)

static const struct { const char *name, *what; } levels[] =
{
    [SLEEP_DOZE] = { "1 Doze",
        "Only the processor pauses.\n" },
    [SLEEP_WAIT] = { "2 Wait",
        "The processor is switched off, all\nelse runs on.\n" },
    [SLEEP_STOP] = { "3 Stop",
        "All clocks off, memory keeps itself.\nIT MAY NOT WAKE UP. Nothing breaks\n"
        "then, a restart is enough.\n" },
};

static void show(void)
{
    /* The other ways to the screen show FRAME all the time */
    if (lcd_get_path() == LCD_PATH_SPI)
        panel_write_rect((uint8_t *)FRAME, FRAME_STRIDE, 0, 0,
                         LCD_WIDTH, LCD_HEIGHT);
}

static uint32_t test_value(uint32_t i)
{
    return i * 0x9e3779b1 ^ i >> 7;
}

static void fill_ram(void)
{
    for (uint32_t i = 0; i < TEST_WORDS; i++)
        TEST_RAM[i] = i < TEST_WORDS - DIRTY_WORDS ? test_value(i) :
                                                     ~test_value(i);
    commit_discard_dcache_range(TEST_RAM, TEST_WORDS * 4);
    /* Only the caches have the last of it: wrong if sleep loses that */
    for (uint32_t i = TEST_WORDS - DIRTY_WORDS; i < TEST_WORDS; i++)
        TEST_RAM[i] = test_value(i);
}

static unsigned int bad_ram_words(void)
{
    unsigned int bad = 0;

    commit_discard_dcache_range(TEST_RAM, TEST_WORDS * 4);
    for (uint32_t i = 0; i < TEST_WORDS; i++)
        bad += TEST_RAM[i] != test_value(i);
    return bad;
}

/* The L2 off and its auxiliary register written, as l2_enable() did after a
 * sleep: at once, or when it is really off. No memory is written in between.
 * Returns cpu_pending() after it. */
uint32_t l2_order(uintptr_t l2, bool wait);
asm (
"   .section .text.l2_order, \"ax\", %progbits  \n"
"   .arm                                        \n"
"   .global l2_order                            \n"
"   .type   l2_order, %function                 \n"
"l2_order:                                      \n"
"   stmfd   sp!, {r4, lr}                       \n"
"   mov     r3, #0                              \n"
"   mov     r2, #0x100000                       \n" /* for all loops */
"   mcr     p15, 0, r3, c7, c14, 0              \n"
"   mcr     p15, 0, r3, c7, c10, 4              \n"
"   mov     r12, #0xff                          \n"
"   str     r12, [r0, #0x7fc]                   \n"
"1: ldr     r12, [r0, #0x7fc]                   \n"
"   tst     r12, #0xff                          \n"
"   subnes  r2, r2, #1                          \n"
"   bne     1b                                  \n"
"   str     r3, [r0, #0x730]                    \n"
"1: ldr     r12, [r0, #0x730]                   \n"
"   tst     r12, #1                             \n"
"   subnes  r2, r2, #1                          \n"
"   bne     1b                                  \n"
"   ldr     r4, [r0, #0x104]                    \n"
"   str     r3, [r0, #0x100]                    \n"
"   cmp     r1, #0                              \n"
"   beq     2f                                  \n"
"1: ldr     r12, [r0, #0x100]                   \n"
"   tst     r12, #1                             \n"
"   subnes  r2, r2, #1                          \n"
"   bne     1b                                  \n"
"2: str     r4, [r0, #0x104]                    \n"
"   mcr     p15, 0, r3, c7, c10, 4              \n"
"1: ldr     r12, [r0, #0x100]                   \n"
"   tst     r12, #1                             \n"
"   subnes  r2, r2, #1                          \n"
"   bne     1b                                  \n"
"   mrc     p15, 0, r0, c12, c1, 0              \n"
"   ldmfd   sp!, {r4, pc}                       \n"
"   .size   l2_order, . - l2_order              \n"
"   .previous                                   \n"
);

/* 'A' if that left an abort pending, '+' if not, 'x' if the L2 was off */
static char try_l2_order(bool wait)
{
    char result = 'x';
    int oldlevel = disable_irq_save();

    take_abort("before the L2 test, not");
    if (REG32(L2CC_BASE_ADDR + L2_CACHE_CTL_REG) & 1)
    {
        result = l2_order(L2CC_BASE_ADDR, wait) & CPU_PENDING_ABORT ? 'A' : '+';
        l2_enable();
        take_abort("in the L2 test, not");
    }
    restore_irq(oldlevel);
    return result;
}

static bool check(bool good, const char *what)
{
    con_printf("%s: %s\n", good ? "ok" : "BAD", what);
    return good;
}

enum { NOT_TRIED, FAILED, NOT_PROVEN, PASSED };
static const char * const words[] =
    { "not tried", "FAILED", "NOT PROVEN", "PASSED" };

static const char how_to_restart[] =
    "If it hangs, it restarts within 3\nminutes. Then hold Power for 2 seconds\n"
    "at once, or the log is lost.\nStill dark after 3 minutes: use the\nreset hole.\n\n"
    "Take the USB cable out.\n\n"
    "Middle = start, other button = back\n";

static bool start_wanted(void)
{
    show();
    if (stage_wait_button(TIMEOUT_BLOCK) != BUTTON_SELECT)
        return false;

    con_printf("\nRelease the button...\n");
    show();
    for (int i = 0; i < 5*50 && button_read_device() != BUTTON_NONE; i++)
        sleep(HZ / 50);
    return true;
}

/* One sleep and what it says. *failed: something is wrong. Returns NULL if it
 * woke the way it should and really slept, else what is missing. */
static const char *test_part(enum imx37_sleep_level level, int part,
                             struct imx37_sleep_info *info, bool *failed)
{
    enum imx37_wake expected = part == 1 ? WAKE_TIME : WAKE_BUTTON;
    enum imx37_wake wake = imx37_sleep(level, false, part == 1 ? CLOCK_SECONDS :
                                       POWER_SECONDS, NULL, info);
    wdt_feed();
    backlight_hw_on();
    con_clear();
    con_printf("Part %d: %s, %u s, timer %u.%03u s\n%s\n", part,
               imx37_wake_name(wake), info->seconds, info->timer_ms / 1000,
               info->timer_ms % 1000, imx37_slept_name(info->slept));
    show();
    *failed |= level_failed(wake);
    if (wake < 0)
        return imx37_wake_name(wake);
    if (info->slept == SLEPT_TOO_SHORT)
        return "It woke at once";
    if (info->slept != SLEPT_YES)
        return imx37_slept_name(info->slept);
    /* Time can also be over by waking for nothing again and again */
    if (wake != expected ||
        (part == 1 && !info->clock_alarms && !info->timer_alarms))
        return part == 1 ? "Not woken by the clock" : "Power was not pressed";
    return NULL;
}

static int test_level(enum imx37_sleep_level level)
{
    const char *name = levels[level].name;
    struct imx37_sleep_info info[2];
    bool failed = false;

    memset(info, 0, sizeof (info));
    con_clear();
    con_printf("Sleep test %s\n\n%s\n", name, levels[level].what);
    con_printf("Part 1: the screen goes dark. Press\nNOTHING. It wakes by itself after\n"
               "about %d seconds.\n\n", CLOCK_SECONDS + 2);
    con_printf("Part 2: dark again. Wait 10 seconds,\nthen TAP Power. Do not hold it.\n\n");
    con_printf("%s", how_to_restart);
    if (!start_wanted())
        return NOT_TRIED;

    uint32_t crc_before, crc_after;
    bool card = stage_sd_crc(&crc_before);
    const uint32_t aborts_before = aborts_taken;
    wdt_feed();
    fill_ram();
    wdt_feed();
    int mv = _battery_voltage();
    con_printf("Battery %d mV. Part 1, press nothing.\n", mv);
    show();
    sleep(HZ);

    const char *missing = test_part(level, 1, &info[0], &failed);
    if (!missing)
    {
        con_printf("\nNow part 2. When it is dark, wait 10\nseconds, then TAP Power.\n");
        show();
        wdt_feed();
        sleep(4*HZ);
        missing = test_part(level, 2, &info[1], &failed);
    }

    const uint32_t aborts = aborts_taken - aborts_before;
    unsigned int bad = bad_ram_words();
    wdt_feed();
    con_clear();
    for (int i = 0; i < 2; i++)
        con_printf("Part %d: %u s, timer %u ms, waits %u\n  alarms %u %u, %s\n",
                   i + 1, info[i].seconds, info[i].timer_ms, info[i].rounds,
                   info[i].clock_alarms, info[i].timer_alarms,
                   imx37_slept_name(info[i].slept));
    con_printf("Aborts at the wait: %lu\n", (unsigned long)aborts);
    failed |= aborts != 0;
    int status = pmu_read(AS3514_IRQ_ENRD0, 0);
    int mv_after = _battery_voltage();
    con_printf("Battery %d mV before, %d after\n", mv, mv_after);
    if (bad)
        con_printf("%u words differ\n", bad);
    failed |= !check(bad == 0, "32 MB of memory");
    failed |= !check(status >= 0 && pmu_read(AS3514_SYSTEM, 0) == pmu_id &&
                     pmu_identified() && mv_after > 3300 && mv_after < 4400,
                     "I2C and power chip");

    uint32_t errors = 0;
    failed |= !check(lcd_active() && (lcd_get_path() == LCD_PATH_SPI ||
                                      ipu_count_frames(200, &errors) > 0),
                     "screen");

    long tick = current_tick;
    unsigned long start = usec_timer();
    sleep(HZ / 2);
    unsigned long us = usec_timer() - start;
    failed |= !check(us > 480000 && us < 530000 && current_tick - tick >= HZ / 2,
                     "tick");

    if (stage_sd_crc(&crc_after))
        failed |= !check(card && crc_after == crc_before, "4 MB of the card");
    else
    {
        failed |= card;
        con_printf("%s: card not read\n", card ? "BAD" : "--");
        if (!missing)
            missing = "No card to read";
    }

    /* Not part of the result. "A" at once and "+" when waited is what
     * l2_enable() is based on. */
    char at_once = try_l2_order(false), waited = try_l2_order(true);
    con_printf("L2 off, at once %c waited %c status %lx\n", at_once, waited,
               (unsigned long)abort_status);

    /* Not part of the result: the register is a guess, the time only a hint */
    if (level >= SLEEP_WAIT)
        con_printf("Processor without power: %s\n",
                   info[0].core_was_off || info[1].core_was_off ? "shown" :
                                                                  "not shown");
    if (info[0].late_us >= 0)
        con_printf("Back %d us after the alarm\n", info[0].late_us);

    int result = failed ? FAILED : missing ? NOT_PROVEN : PASSED;
    con_printf("\nRESULT: level %s: %s\n", name, words[result]);
    if (missing)
        con_printf("%s.\n%s", missing, failed ? "" : "Nothing is broken. Try again.\n");
    else if (!failed)
        con_printf("Slept %u and %u s, woken by the clock\nand by Power.\n",
                   info[0].seconds, info[1].seconds);
    con_printf("\nTake a photo. Any button = back\n");
    con_big(0, LCD_HEIGHT - 30, 3, result == PASSED ? "SLEEP GOOD" :
                                   result == FAILED ? "SLEEP BAD" : "NOT PROVEN");
    show();
    stage_wait_button(TIMEOUT_BLOCK);
    return result;
}

#ifdef SLEEP_LOOP
/* For the emulator: 20 sleeps at each level, by turns until the clock and until
 * a button, which is pressed now and then */
static int test_loop(void)
{
    uint32_t first, crc;
    int bad = 0;

    lcd_init_device();
    backlight_hw_init();
    bool card = stage_sd_crc(&first);
    for (int level = SLEEP_DOZE; level <= SLEEP_STOP; level++)
    {
        int woke[3] = { 0 };
        for (int i = 0; i < 20; i++)
        {
            struct imx37_sleep_info info;
            uint32_t before = aborts_taken;
            wdt_feed();
            fill_ram();
            while (button_read_device() != BUTTON_NONE)
                sleep(HZ / 50);
            enum imx37_wake wake = imx37_sleep(level, false, i & 1 ? 30 : 3,
                                               NULL, &info);
            wdt_feed();
            woke[wake == WAKE_TIME ? 0 : wake == WAKE_BUTTON ? 1 : 2]++;
            unsigned int words = bad_ram_words();
            wdt_feed();
            bool same = stage_sd_crc(&crc) && crc == first;
            if (words || !same || aborts_taken != before || info.rounds > 3 ||
                (wake != WAKE_TIME && wake != WAKE_BUTTON))
            {
                bad++;
                ramlog_printf("loop: BAD level %d round %d: %s, words %u, card "
                              "%d, aborts %lu, rounds %u", level, i,
                              imx37_wake_name(wake), words, same,
                              (unsigned long)(aborts_taken - before),
                              info.rounds);
            }
        }
        ramlog_printf("loop: level %d: 20 done, clock %d, button %d, other %d, "
                      "bad so far %d", level, woke[0], woke[1], woke[2], bad);
    }
    ramlog_printf("loop: END card %d bad %d", card, bad);
    stage_wait_button(TIMEOUT_BLOCK);
    return bad;
}
#endif

int stage_sleep(void)
{
    int result[SLEEP_STOP + 1] = { 0 };
    int selected = SLEEP_STOP;

#ifdef SLEEP_LOOP
    return test_loop();
#endif

    con_printf("Starting our own screen driver...\n");
    lcd_init_device();
    if (lcd_get_path() != LCD_PATH_NONE)
        con_init((void *)FRAME, FRAME_STRIDE, 24);
    backlight_hw_init();

    while (1)
    {
        con_clear();
        con_printf("Sleep test\n\n"
                   "1. Take the USB cable out.\n"
                   "2. Press Middle, read, press Middle\n   again. The screen goes dark.\n"
                   "3. Press nothing. After about %d s it\n   wakes by itself.\n", CLOCK_SECONDS + 2);
        con_printf("4. It goes dark again. Wait 10 seconds,\n   then tap Power once.\n"
                   "5. Take a photo of the result.\n\n");
        for (int i = SLEEP_DOZE; i <= SLEEP_STOP; i++)
            con_printf("%c %s: %s\n", i == selected ? '>' : ' ',
                       levels[i].name, words[result[i]]);
        con_printf("\nMiddle = go on with the one at >\n"
                   "Up/Down = another one, not needed\nPower = stop the test\n");
        show();

        int button = stage_wait_button(TIMEOUT_BLOCK);
        if (button == BUTTON_POWER)
            break;
        else if (button == BUTTON_UP && selected > SLEEP_DOZE)
            selected--;
        else if (button == BUTTON_DOWN && selected < SLEEP_STOP)
            selected++;
        else if (button == BUTTON_SELECT)
        {
            int rc = test_level(selected);
            if (rc != NOT_TRIED)
                result[selected] = rc;
        }
    }

    con_clear();
    int passed = 0, others = 0;
    for (int i = SLEEP_DOZE; i <= SLEEP_STOP; i++)
    {
        con_printf("%s: %s\n", levels[i].name, words[result[i]]);
        passed += result[i] == PASSED;
        others += result[i] == FAILED || result[i] == NOT_PROVEN;
    }
    return passed && !others ? 0 : -1;
}

#endif /* BOOTLOADER */
