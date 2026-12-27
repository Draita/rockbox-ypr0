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
#include "guarded_writes.h"
#include "kernel.h"
#include "panic.h"
#include "imx37.h"
#include "gpio-imx37.h"
#include "tzic-imx37.h"
#include "mmu-imx37.h"
#include "ccm-imx37.h"
#include "console-ypr0n.h"
#include "ramlog.h"
#include "cold-ypr0n.h"
#include "blackbox-ypr0n.h"
#ifndef BOOTLOADER
#include "start-ypr0n.h"
#endif
#ifdef YPR0N_USB_HW
#include "usb.h"
#endif
#ifndef BOOTLOADER
#include "crash-ypr0n.h"
#endif
#ifdef YPR0N_MENU
#include "lcd-target.h"
#endif

/** Watchdog **/
#define WDOG_WCR        REG16(WDOG1_BASE_ADDR + 0)
#define WDOG_WSR        REG16(WDOG1_BASE_ADDR + 2)
#define WDOG_WRSR       REG16(WDOG1_BASE_ADDR + 4)
#define WDOG_WRSR_TOUT  (1 << 1)
#define WDOG_WCR_WDE    (1 << 2)
#define WDOG_WCR_SRS    (1 << 4)
#define WDOG_WCR_WDA    (1 << 5)

#ifndef BOOTLOADER
static long wdt_fed;
#endif

static void feed(void)
{
#ifndef BOOTLOADER
    wdt_fed = current_tick;
#endif
#ifdef YPR0N_BOX
    box_progress();
#endif
    /* Both halves have to come together */
    int oldlevel = disable_irq_save();
    WDOG_WSR = 0x5555;
    WDOG_WSR = 0xaaaa;
    restore_irq(oldlevel);
}

void wdt_feed(void)
{
#ifndef BOOTLOADER
    if (start_running())    /* it has one limit for everything */
        return;
#endif
    feed();
}

#ifndef BOOTLOADER
static unsigned int main_thread;
static long main_waited;

void wdt_set_main(void)
{
    main_thread = thread_self();
#ifdef YPR0N_BOX
    box_main_is(main_thread);
#endif
}

void wdt_log_hang(void)
{
    crash_hang(main_thread);
}

/* From battery_tick(): a few seconds before the watchdog restarts the player,
 * say where it hangs */
void wdt_tick(void)
{
    start_tick();
    if (current_tick - wdt_fed == HZ * 120)
    {
        set_cpu_frequency(0);   /* as in system_reboot() */
        wdt_log_hang();
    }
}

void wdt_main_waits(void)
{
    main_waited = current_tick;
    if (thread_self() == main_thread)
        start_button_wait();
    wdt_feed();
#ifdef YPR0N_BOX
#ifdef BOX_TEST
    box_test();
#endif
    if (thread_self() == main_thread)
        box_main_waits();
#endif
}

void wdt_work(void)
{
    if (TIME_BEFORE(current_tick, main_waited + HZ*60*15))
        wdt_feed();
}

void wdt_card_read(void)
{
    if (thread_self() == main_thread)
        wdt_work();
}
#endif

void wdt_require(void)
{
    if (!(WDOG_WCR & WDOG_WCR_WDE))
        system_reboot();
}

void wdt_arm(unsigned int seconds)
{
    seconds = MIN(MAX(seconds, 1), 127);
    /* The other bits as the loader set them. SRS and WDA act when 0. */
    WDOG_WCR = (WDOG_WCR & 0xff) | (seconds * 2) << 8 |
               WDOG_WCR_SRS | WDOG_WCR_WDA | WDOG_WCR_WDE;
    feed(); /* the new time counts from here */
}

void system_reboot(void)
{
    box_text("reboot");
    set_cpu_frequency(0);   /* MBoot expects the high voltage; first, the
                               steps below take time */
#ifdef HAVE_GUARDED_WRITES
    sdguard_finish();
#endif
#if defined(YPR0N_USB_HW) && !defined(BOOTLOADER)
    usb_ypr0n_disconnect();
#endif
    disable_interrupt(IRQ_FIQ_STATUS);
#ifndef BOOTLOADER
    ramlog_puts("restart"); /* so it was not the watchdog, see crash_look() */
#endif
    box_end(BOX_RESTART);   /* unless it is known to be something else */
    /* The RAM log must be in the RAM itself. It is written uncached, this is
     * for the write buffer. */
    asm volatile ("mcr p15, 0, %0, c7, c10, 4" : : "r"(0));
    gpio_mute(true); /* against a pop */
    gpio_radio_off();
    /* As MBoot does it: reset now, and otherwise when the time is up, which
     * is set to the shortest */
    WDOG_WCR = 0x24;
    while (1);
}

/** L2 cache **/

/* How often mmu-armv6.S looks if an operation has ended */
uint32_t l2_wait_limit USED_ATTR = 0x40000;

/* From there, when an operation never ends. Interrupts are off. */
void USED_ATTR l2_timeout(void)
{
    if (l2_wait_limit == 1)
        return;
    l2_wait_limit = 1;
    ramlog_puts("L2 cache: operation does not end");

    /* Off since the start (system_init) is only slow, nothing is in it */
    if (REG32(L2CC_BASE_ADDR + L2_CACHE_CTL_REG) & 1)
        panicf("L2 cache does not answer");
}

/** Low power **/
#define PLAT_LPC        REG32(ARM1176_BASE_ADDR + 0x14)
#define CCM_CBCDR3      REG32(CCM_BASE_ADDR + 0x1c)
#define CCM_CLPCR       REG32(CCM_BASE_ADDR + 0x74)
#define GPC_PGR         REG32(GPC_BASE_ADDR + 0x04)
#define SRPGC_ARM       REG32(GPC_BASE_ADDR + 0x2a0)

void system_wfi_is_wait(void)
{
    /* mxc_cpu_lp_set(WAIT_CLOCKED), kernel 0xc0023a34. Without this the first
     * WFI would do what Linux chose last: switch off the core, and wake up
     * through the boot ROM. */
    ccm_gate(CG_GPC_DVFS, true); /* Linux has it off here. Stays on: the bus
                                  * may hang without it. */
    PLAT_LPC &= ~(1 << 16);
    CCM_CLPCR &= ~3;
    GPC_PGR &= ~(3 << 8);
    SRPGC_ARM &= ~1;
}

/** Start **/
#if defined(YPR0N_IDLE_WFI_SAFE) && !defined(BOOTLOADER)
#define IDLE_NAME   "stops the CPU, L1 off"
#elif defined(YPR0N_BOX)
#define IDLE_NAME   "by a switch, below"
#else
#define IDLE_NAME   "runs on"
#endif

void system_init(void)
{
#ifndef YPR0N_MENU /* that has its own limit too, see button_tick() */
    wdt_require();
#endif
#if defined(YPR0N_USB_HW) && !defined(BOOTLOADER)
    usb_ypr0n_look();
#endif
    cold_clocks();
    gpt_start();
#ifdef YPR0N_BOX
    box_start(WDOG_WRSR);
#endif
#ifndef BOOTLOADER
    crash_look(WDOG_WRSR & WDOG_WRSR_TOUT);
#endif
    ramlog_init();
    con_init(NULL, 0, 0);
    ramlog_printf("native start, reset reason %x, watchdog %x",
                  WDOG_WRSR, WDOG_WCR);
#ifndef BOOTLOADER
    crash_log_start();
#endif
#ifdef YPR0N_BOX
    box_log_start();
    box_switches_start();
#endif
    /* One of the IPU's possible clocks. Until Linux first changes its bus
     * speed this has a reset value that nobody has seen. */
    ramlog_printf("CBCDR3 %lx", (unsigned long)CCM_CBCDR3);

    system_wfi_is_wait();
    tzic_init();
    gpio_init();
    cold_board();

    ramlog_printf("L2 cache: was %s, pending %lx, idle %s",
                  REG32(L2CC_BASE_ADDR + L2_CACHE_CTL_REG) & 1 ? "on" : "off",
                  (unsigned long)cpu_pending(), IDLE_NAME);
    /* It can be on even so. l2_timeout() sees to it when it's needed. */
    if (!l2_enable())
        ramlog_puts("L2 cache: no answer");
    if (cpu_pending() & CPU_PENDING_ABORT)
        ramlog_puts("L2 cache: an abort is pending");

#ifdef YPR0N_BOX
    memcheck_start();
#endif
#ifndef BOOTLOADER
    /* Some screens don't look at the buttons for a while */
    start_begin();
#endif
}

/** Crashes **/

/* As pushed by crt0.S */
struct exception_regs
{
    uint32_t sp, lr;    /* of the interrupted code */
    uint32_t r[13];
    uint32_t pc;
};

static const char * const names[] =
{
    "Undefined instruction", "Prefetch abort", "Data abort",
    "Divide by zero", "SWI", "Call to address 0"
};

void NORETURN_ATTR UIE(unsigned int pc, unsigned int num);

void NORETURN_ATTR USED_ATTR exception_handler(unsigned int num,
                                               const struct exception_regs *regs,
                                               uint32_t psr)
{
    static bool again;
    uint32_t status, address;

    /* The report itself crashed: the log has what there is */
    if (again)
        system_reboot();
    again = true;
    box_text("CRASH");
    box_event(BOX_TEXT, 0x203a7461 /* "at: " */, 0);
    box_end(BOX_CRASH);
#ifdef HAVE_GUARDED_WRITES
    sdguard_kill();
#endif
    set_cpu_frequency(0);   /* in case the low voltage is the reason */
    gpio_mute(true);
    gpio_radio_off();

    con_printf("*** %s\nat %08lx, from %08lx\n", names[num],
               (unsigned long)regs->pc, (unsigned long)regs->lr);

    if (num == 1)
    {
        asm volatile ("mrc p15, 0, %0, c5, c0, 1" : "=r"(status));
        con_printf("%s, status %lx\n", mmu_fault_name(status),
                   (unsigned long)status);
    }
    else if (num == 2)
    {
        asm volatile ("mrc p15, 0, %0, c5, c0, 0" : "=r"(status));
        asm volatile ("mrc p15, 0, %0, c6, c0, 0" : "=r"(address));
        con_printf("%s %08lx: %s, status %lx\n",
                   status & (1 << 11) ? "writing" : "reading",
                   (unsigned long)address, mmu_fault_name(status),
                   (unsigned long)status);
    }

    con_printf("psr %08lx sp %08lx\n", (unsigned long)psr,
               (unsigned long)regs->sp);
    for (int i = 0; i < 13; i++)
        con_printf("r%d %08lx%c", i, (unsigned long)regs->r[i],
                   i % 3 == 2 || i == 12 ? '\n' : ' ');
#ifndef BOOTLOADER
    crash_thread(psr);
    crash_trace(regs->sp);
#endif

#ifdef BOOTLOADER
    system_exception_wait();
    system_reboot();
#else
    UIE(regs->pc, MIN(num, 4)); /* the same on the screen */
#endif
    while (1);
}

/* Until Power is pressed, at most half a minute. The watchdog is not fed here,
 * so it may be faster. */
void system_exception_wait(void)
{
    con_printf("Power = restart. When the screen goes\n"
               "dark, hold Power for 2 seconds.\n");
#ifdef YPR0N_MENU
    /* Nothing sends the picture by itself */
    panel_write_rect((uint8_t *)FRAME, FRAME_STRIDE, 0, 0,
                     LCD_WIDTH, LCD_HEIGHT);
#endif
    /* A button that is stuck, or still held, doesn't count */
    bool released = false;
    for (int i = 0; i < 30 * 100; i++)
    {
        udelay(10000);
        if (!gpio_read(2, 16))
            released = true;
        else if (released)
            break;
    }
}

/* Toolchains made for Linux raise a signal here */
void NORETURN_ATTR __aeabi_idiv0(void);
void NORETURN_ATTR __aeabi_ldiv0(void);

void __aeabi_idiv0(void)
{
    panicf("Division by zero, from %p", __builtin_return_address(0));
    while (1);
}

void __aeabi_ldiv0(void)
{
    panicf("Division by zero, from %p", __builtin_return_address(0));
    while (1);
}

#ifndef BOOTLOADER
/* Starting another firmware from here is not supported: the DMA of the screen
 * and the sound would go on writing into it. The loader under Linux is the
 * way to start one. */
void NORETURN_ATTR rolo_restart(const unsigned char *source,
                                unsigned char *dest, int length)
{
    (void)source; (void)dest; (void)length;
    ramlog_puts("ROLO is not supported, restarting");
    system_reboot();
}
#endif
