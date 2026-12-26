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
#include "power.h"
#include "powermgmt.h"
#include "console-ypr0n.h"
#include "../../../../../../bootloader/ypr0n-stages.h"

#define CLOCK_SECONDS   15  /* part 1: nobody presses anything */
#define POWER_SECONDS   45  /* part 2: at most */
#define OFF_SECONDS     90  /* instead of Rockbox's 2 days. Two rounds. */

/* Half of the RAM, from behind the program on */
#define TEST_RAM        ((uint32_t *)0x41000000)
#define TEST_WORDS      (0x02000000 / 4)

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
#define OFF_TEST    (SLEEP_STOP + 1)    /* in the menu, behind the levels */
#define VOLT_TEST   (SLEEP_STOP + 2)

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
        TEST_RAM[i] = test_value(i);
    commit_discard_dcache_range(TEST_RAM, TEST_WORDS * 4);
}

static unsigned int bad_ram_words(void)
{
    unsigned int bad = 0;

    commit_discard_dcache_range(TEST_RAM, TEST_WORDS * 4);
    for (uint32_t i = 0; i < TEST_WORDS; i++)
        bad += TEST_RAM[i] != test_value(i);
    return bad;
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
    const char *name = lower_voltage ? "5 Stop, low voltage" : levels[level].name;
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

    unsigned int bad = bad_ram_words();
    wdt_feed();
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
    con_printf("\nAny button = back\n");
    show();
    stage_wait_button(TIMEOUT_BLOCK);
    return result;
}

/* What system_suspend() in Rockbox does after 2 days */
static void test_off(void)
{
    con_clear();
    con_printf("Switch off while asleep\n\n"
               "In Rockbox this comes after 2 days,\nhere after %d seconds.\n\n"
               "The screen goes dark. Press nothing.\nWait 2 minutes, then TAP Power:\n"
               "- nothing happens: it is off. Good.\n  Hold Power to start it.\n"
               "- this program is back: BAD\n\n", OFF_SECONDS);
    con_printf("%s", how_to_restart);
    if (!start_wanted())
        return;

    struct imx37_sleep_info info;
    enum imx37_wake wake = imx37_sleep(SLEEP_STOP, true, OFF_SECONDS, NULL,
                                       &info);
    wdt_feed();
    if (wake == WAKE_TIME)
    {
        ramlog_puts("sleep: long enough, switching off");
        power_off();
    }

    con_clear();
    con_printf("NOT SWITCHED OFF, woken after %u s by\n%s\n\nAny button = back\n",
               info.seconds, imx37_wake_name(wake));
    show();
    stage_wait_button(TIMEOUT_BLOCK);
}

int stage_sleep(void)
{
    int result[SLEEP_STOP + 1] = { 0 };
    int volt_result = NOT_TRIED;
    int selected = SLEEP_STOP;

    con_printf("Starting our own screen driver...\n");
    lcd_init_device();
    if (lcd_get_path() != LCD_PATH_NONE)
        con_init((void *)FRAME, FRAME_STRIDE, 24);
    backlight_hw_init();

    while (1)
    {
        con_clear();
        con_printf("Sleep tests\n\n");
        for (int i = SLEEP_DOZE; i <= SLEEP_STOP; i++)
            con_printf("%c %s: %s\n", i == selected ? '>' : ' ',
                       levels[i].name, words[result[i]]);
        con_printf("%c 4 Switch off while asleep\n",
                   selected == OFF_TEST ? '>' : ' ');
        con_printf("%c 5 Stop, low voltage: %s\n",
                   selected == VOLT_TEST ? '>' : ' ',
                   result[SLEEP_STOP] == PASSED ? words[volt_result] :
                                                  "first 3");
        con_printf("\nUp/Down = choose\nMiddle = read about it and start\n"
                   "Power = end\n");
        show();

        int button = stage_wait_button(TIMEOUT_BLOCK);
        if (button == BUTTON_POWER)
            break;
        else if (button == BUTTON_UP && selected > SLEEP_DOZE)
            selected--;
        else if (button == BUTTON_DOWN && selected < VOLT_TEST)
            selected++;
        else if (button == BUTTON_SELECT && selected == OFF_TEST)
            test_off();
        else if (button == BUTTON_SELECT && selected == VOLT_TEST)
        {
            /* Without a good level 3 a failure here would say nothing */
            if (result[SLEEP_STOP] != PASSED)
                continue;
            lower_voltage = true;
            int rc = test_level(SLEEP_STOP);
            lower_voltage = false;
            if (rc != NOT_TRIED)
                volt_result = rc;
        }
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
    con_printf("5 Stop, low voltage: %s\n", words[volt_result]);
    others += volt_result == FAILED || volt_result == NOT_PROVEN;
    return passed && !others ? 0 : -1;
}

#endif /* BOOTLOADER */
