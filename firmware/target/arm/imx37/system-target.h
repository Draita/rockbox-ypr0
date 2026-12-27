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
#ifndef SYSTEM_TARGET_H
#define SYSTEM_TARGET_H

#include <stdbool.h>
#include "imx37.h"
#include "system-arm.h"
#include "cpucache-arm.h"
#include "mmu-imx37.h"

#ifdef YPR0N_IDLE_WFI
#error It hung on the player. YPR0N_IDLE_WFI_SAFE has the L1 caches off.
#endif
#ifdef YPR0N_CPUFREQ
/* For each idle, with interrupts off. wfi: the CPU could stop now, as far as
 * the cable and the sound go. Returns whether the voltage is high enough: a CPU
 * that hangs is reset by the watchdog at the voltage it has. */
bool cpufreq_idle(bool wfi);
#define CPUFREQ_DEFAULT     200000000
#define CPUFREQ_NORMAL      200000000
#else
#define CPUFREQ_DEFAULT     CPU_FREQ
#define CPUFREQ_NORMAL      CPU_FREQ
#endif
#define CPUFREQ_MAX         CPU_FREQ

/* From gpt_start() on, which system_init() calls first */
static inline unsigned long usec_timer(void)
{
    return GPTCNT;
}

/* Should the timer ever stand still, the loop count ends the wait: one read
 * takes well over 10 ns */
static inline void udelay(unsigned long usecs)
{
    unsigned long start = GPTCNT;
    unsigned long limit = (usecs + 10) * 100;
    while (GPTCNT - start <= usecs && --limit);
}

/* kernel-imx37.c. All interrupts of the GPT come together there. */
void gpt_start(void);
/* Call fn once, in interrupt context, when GPTCNT reaches `at`. fn may set the
 * next one. NULL cancels. */
void gpt_set_alarm(uint32_t at, void (*fn)(void));

/* What would end a WFI: bit 8 an abort, 7 IRQ, 6 FIQ, also when masked. Only
 * a register of the CPU (ARM1176 TRM, 3.2.45). */
#define CPU_PENDING_ABORT   (1 << 8)
static inline uint32_t cpu_pending(void)
{
    uint32_t isr;
    asm volatile ("mcr p15, 0, %1, c7, c10, 4 \n"
                  "mrc p15, 0, %0, c12, c1, 0 \n" : "=&r"(isr) : "r"(0));
    return isr;
}

/** Watchdog. The loader starts it and nothing can stop it again. **/
/* First of all: without it nothing would end a hang, so restart if it's off */
void wdt_require(void);
/* Change the time to 1 to 127 s, start it if it is off, and feed it */
void wdt_arm(unsigned int seconds);
/* Only for the main loop: never from an interrupt or another thread */
void wdt_feed(void);
/* The caller is the main thread */
void wdt_set_main(void);
/* The main thread waits for a button: whatever it did has ended */
void wdt_main_waits(void);
/* Every tick: logs where the main thread hangs, before the watchdog acts */
void wdt_tick(void);
/* The same now. Only from the tick. */
void wdt_log_hang(void);
/* Something the main thread does, or waits for, got a bit further. That feeds
 * too, but for a quarter of an hour at most: it can also go round in circles. */
void wdt_work(void);
/* The same after each read from the card, ignored from other threads */
void wdt_card_read(void);

/* Interrupts keep the core clocked and powered in WFI, as Linux's mode
 * WAIT_CLOCKED. Linux itself idles with power off. */
void system_wfi_is_wait(void);

#endif /* SYSTEM_TARGET_H */
