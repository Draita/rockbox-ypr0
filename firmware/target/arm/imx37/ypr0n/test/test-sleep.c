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

#define TEST_SECONDS    90

/* Half of the RAM, from behind the program on */
#define TEST_RAM        ((uint32_t *)0x41000000)
#define TEST_WORDS      (0x02000000 / 4)

static const struct { const char *name, *what; } levels[] =
{
    [SLEEP_DOZE] = { "1 Doze",
        "Only the processor pauses. Safe: the\nother stages do this all the time.\n" },
    [SLEEP_WAIT] = { "2 Wait",
        "The processor is switched off, all\nelse runs on. Nobody has tried this on\nthis player. IT MAY NOT WAKE UP.\n"
        "Nothing breaks then, a restart is\nenough.\n" },
    [SLEEP_STOP] = { "3 Stop",
        "All clocks off, memory keeps itself.\nNobody has tried this on this player.\n"
        "IT MAY NOT WAKE UP. Nothing breaks\nthen, a restart is enough.\n" },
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

/* Returns 1 passed, 0 failed, -1 not started */
static int test_level(enum imx37_sleep_level level)
{
    struct imx37_sleep_info info;

    con_clear();
    con_printf("Sleep test %s\n\n%s\n", levels[level].name, levels[level].what);
    con_printf("The screen goes dark.\nWait 10 seconds, then TAP Power.\n"
               "Do not hold it: that switches off.\n\n"
               "It also wakes by itself after\n%d seconds. ", TEST_SECONDS);
    con_printf("If it hangs, it restarts\nwithin 3 minutes. Then hold Power\n"
               "for 2 seconds at once, or the log is\nlost.\n"
               "Still dark after 3 minutes: use the\nreset hole.\n\n"
               "Take the USB cable out.\n\n"
               "Middle = start, other button = back\n");
    show();
    if (stage_wait_button(TIMEOUT_BLOCK) != BUTTON_SELECT)
        return -1;

    con_printf("\nRelease the button...\n");
    show();
    for (int i = 0; i < 5*50 && button_read_device() != BUTTON_NONE; i++)
        sleep(HZ / 50);

    wdt_feed();
    fill_ram();
    wdt_feed();
    int mv = _battery_voltage();
    con_printf("Battery %d mV. Going to sleep.\n", mv);
    show();
    sleep(HZ);

    enum imx37_wake wake = imx37_sleep(level, TEST_SECONDS, NULL, &info);
    wdt_feed();

    con_clear();
    con_printf("Sleep test %s\n\n", levels[level].name);
    if (wake < 0)
    {
        con_printf("Did not sleep:\n%s\n\nAny button = back\n",
                   imx37_wake_name(wake));
        show();
        stage_wait_button(TIMEOUT_BLOCK);
        return -1;
    }

    con_printf("Woken by: %s\n", imx37_wake_name(wake));
    con_printf("Slept %u s (timer: %u.%03u s)\n", info.seconds,
               info.timer_ms / 1000, info.timer_ms % 1000);
    con_printf("%u rounds: %u clock, %u timer, %u odd\n\n", info.rounds,
               info.clock_alarms, info.timer_alarms, info.spurious);

    unsigned int bad = bad_ram_words();
    wdt_feed();
    int status = pmu_read(AS3514_IRQ_ENRD0, 0);
    int mv_after = _battery_voltage();
    con_printf("Battery %d mV before, %d after\n", mv, mv_after);

    bool good = check(wake != WAKE_UNKNOWN, "a known reason");
    if (bad)
        con_printf("%u words differ\n", bad);
    good &= check(bad == 0, "32 MB of memory");
    good &= check(status >= 0 && pmu_read(AS3514_SYSTEM, 0) == pmu_id &&
                  pmu_identified() && mv_after > 3300 && mv_after < 4400,
                  "I2C and power chip");

    uint32_t errors = 0;
    good &= check(lcd_active() && (lcd_get_path() == LCD_PATH_SPI ||
                                   ipu_count_frames(200, &errors) > 0),
                  "screen");

    long tick = current_tick;
    unsigned long start = usec_timer();
    sleep(HZ / 2);
    unsigned long us = usec_timer() - start;
    good &= check(us > 480000 && us < 530000 && current_tick - tick >= HZ / 2,
                  "tick");

    con_printf("\n%s\n", good ? "PASSED" : "FAILED");
    if (level != SLEEP_STOP && !info.clock_alarms && !info.timer_alarms)
        con_printf("(To test the alarm as well, press\nnothing next time.)"
                   "\n");
    con_printf("\nAny button = back\n");
    show();
    stage_wait_button(TIMEOUT_BLOCK);
    return good;
}

int stage_sleep(void)
{
    static const char * const words[] = { "not tried", "FAILED", "passed" };
    int result[SLEEP_STOP + 1] = { 0 }; /* index into words */
    int selected = SLEEP_DOZE;

    con_printf("Starting our own screen driver...\n");
    lcd_init_device();
    if (lcd_get_path() != LCD_PATH_NONE)
        con_init((void *)FRAME, FRAME_STRIDE, 24);
    backlight_hw_init();

    while (1)
    {
        con_clear();
        con_printf("Sleep tests\n\nDo them in this order.\n\n");
        for (int i = SLEEP_DOZE; i <= SLEEP_STOP; i++)
            con_printf("%c %s: %s\n", i == selected ? '>' : ' ',
                       levels[i].name, words[result[i]]);
        con_printf("\nUp/Down = choose\nMiddle = read about it and start\n"
                   "Power = end\n");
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
            if (rc >= 0)
                result[selected] = rc + 1;
        }
    }

    con_clear();
    int passed = 0, failed = 0;
    for (int i = SLEEP_DOZE; i <= SLEEP_STOP; i++)
    {
        con_printf("%s: %s\n", levels[i].name, words[result[i]]);
        passed += result[i] == 2;
        failed += result[i] == 1;
    }
    return passed && !failed ? 0 : -1;
}

#endif /* BOOTLOADER */
