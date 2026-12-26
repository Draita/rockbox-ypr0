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
#include "srtc-imx37-internal.h"

/** Registers. Names and bits as in the BSP's crm_regs.h and rtc-mxc_v2.c **/
#define CCM_CCDR            REG32(CCM_BASE_ADDR + 0x04)
#define CCDR_EMI_HS_MASK    (1 << 16)
#define CCM_CLPCR           REG32(CCM_BASE_ADDR + 0x74)
#define CLPCR_LPM_MASK      3
#define CLPCR_SBYOS         (1 << 6)    /* STOP: the 24 MHz crystal too */
#define CLPCR_VSTBY         (1 << 8)
#define CLPCR_STBY_COUNT    (3 << 9)
#define CLPCR_BYPASS_EMI    (1 << 19)

#define PLAT_LPC            REG32(ARM1176_BASE_ADDR + 0x14)
#define PLAT_LPC_DSM        (1 << 16)
#define GPC_PGR             REG32(GPC_BASE_ADDR + 0x04)
#define GPC_PGR_ARMPG_MASK  (3 << 8)
#define GPC_PGR_ARMPG       (1 << 8)
#define SRPGC_ARM           REG32(GPC_BASE_ADDR + 0x2a0)
#define EMPGC0_ARM          REG32(GPC_BASE_ADDR + 0x2c0)
#define EMPGC1_ARM          REG32(GPC_BASE_ADDR + 0x2d0)
#define PGC_PCR             1           /* in these three */

#define TZIC_DSMINT         REG32(TZIC_BASE_ADDR + 0x014)
#define TZIC_ENSET(n)       REG32(TZIC_BASE_ADDR + 0x100 + 4 * (n))
#define TZIC_ENCLEAR(n)     REG32(TZIC_BASE_ADDR + 0x180 + 4 * (n))
#define TZIC_WAKEUP(n)      REG32(TZIC_BASE_ADDR + 0xe00 + 4 * (n))

#define IPU_CONF            REG32(IPU_REG_BASE_ADDR)  /* its parts that run */

#define GPT_SR              REG32(GPT1_BASE_ADDR + 0x08)
#define GPT_IR              REG32(GPT1_BASE_ADDR + 0x0c)
#define GPT_OCR1            REG32(GPT1_BASE_ADDR + 0x10)
#define GPT_OCR2            REG32(GPT1_BASE_ADDR + 0x14)
#define GPT_OF1             (1 << 0)
#define GPT_OF2             (1 << 1)

#define WDOG_WCR            REG16(WDOG1_BASE_ADDR + 0)
#define WCR_WDZST           (1 << 0)            /* stands still in low power */
#define WCR_WDE             (1 << 2)

#define ESDCTL0             REG32(ESDCTL_BASE_ADDR + 0x00)
#define ESDCFG0             REG32(ESDCTL_BASE_ADDR + 0x04)
#define ESDMISC             REG32(ESDCTL_BASE_ADDR + 0x10)
/* As MBoot sets them, at 0x74c and 0x754 */
#define ESDCTL0_MBOOT       0xb2124000
#define ESDCFG0_MBOOT       0x101557a8

/** What wakes: two pins, both active high (kernel 0xc0140bb4) **/
#define PORT_REG(port, reg) REG32(GPIO1_BASE_ADDR + ((port) - 1) * 0x4000 + (reg))
#define GPIO_PSR            0x08
#define GPIO_ICR2           0x10    /* pins 16 to 31 */
#define GPIO_IMR            0x14
#define GPIO_ISR            0x18

static const struct { uint8_t port, pin; } wake_pins[] =
{
    { 2, 16 },  /* power button */
    { 1, 26 },  /* external power */
};
#define NUM_PINS            2

/* See sleep_rounds(). Rounds: at half the watchdog's 127 s, 9 are 9.5 min */
#define SLEEP_CHECK_SECONDS 480
#define SLEEP_CHECK_ROUNDS  9

/** Going to sleep **/

struct lp_regs
{
    uint32_t lpc, clpcr, pgr, srpgc, empgc1;
    bool ipu_handshake;
};

static struct lp_regs lp_read(void)
{
    /* Linux leaves VSTBY set once it was suspended. It asks the power chip for
     * other voltages through a pin, so it is never written back. */
    struct lp_regs regs =
        { PLAT_LPC, CCM_CLPCR & ~CLPCR_VSTBY, GPC_PGR, SRPGC_ARM, EMPGC1_ARM,
          ccm_ipu_has_handshake() };
    return regs;
}

static void lp_write(const struct lp_regs *regs)
{
    ccm_ipu_handshake(regs->ipu_handshake);
    PLAT_LPC = regs->lpc;
    CCM_CLPCR = regs->clpcr;
    GPC_PGR = regs->pgr;
    SRPGC_ARM = regs->srpgc;
    /* Not EMPGC0: "system crash" says the BSP, and the player's kernel leaves
     * it out for chip revision 1.0 (0xc0023b24). It only thinks to have another
     * because MBoot always says 0.0 (0x1164). That memory just stays on. */
    EMPGC1_ARM = regs->empgc1;
}

/* mxc_cpu_lp_set (kernel 0xc0023a34) for its modes 0, 2 and 4 */
static struct lp_regs lp_for_level(enum imx37_sleep_level level,
                                   struct lp_regs regs)
{
    regs.lpc &= ~PLAT_LPC_DSM;
    regs.clpcr &= ~CLPCR_LPM_MASK;
    regs.pgr &= ~GPC_PGR_ARMPG_MASK;
    regs.srpgc &= ~PGC_PCR;
    regs.empgc1 &= ~PGC_PCR;

    if (level >= SLEEP_WAIT)
    {
        regs.lpc |= PLAT_LPC_DSM;
        regs.pgr |= GPC_PGR_ARMPG;
        regs.srpgc |= PGC_PCR;
        regs.empgc1 |= PGC_PCR;
        regs.clpcr |= level == SLEEP_WAIT ? 1 : 2;
        /* Don't wait for an answer from the IPU when it is stopped or has no
         * clock. The kernel does this whenever it switches that clock off. */
        if (!ccm_gate_is_on(CG_IPU) || IPU_CONF == 0)
            regs.ipu_handshake = false;
    }

    if (level == SLEEP_STOP)
    {
        /* Linux sets VSTBY as well, see lp_read() */
        regs.clpcr |= CLPCR_SBYOS | CLPCR_STBY_COUNT;
    }

    return regs;
}

/* Clean the L1 and wait for an interrupt, as v6_flush_kern_cache_all and
 * cpu_v6_do_idle (kernel 0xc00222f0, 0xc0022804). With l2 != 0 the L2 is
 * cleaned and switched off in between, no memory may be written from the first
 * instruction on. Returns 0, or -1 when the L2 didn't answer. */
int sleep_wfi(uintptr_t l2);
asm (
"   .section .text.sleep_wfi, \"ax\", %progbits \n"
"   .arm                                        \n"
"   .align  5                                   \n"
"   .global sleep_wfi                           \n"
"   .type   sleep_wfi, %function                \n"
"sleep_wfi:                                     \n"
"   mov     r3, #0                              \n"
"   mcr     p15, 0, r3, c7, c14, 0              \n" /* clean and drop L1 D */
"   mcr     p15, 0, r3, c7, c10, 4              \n" /* drain write buffer */
"   cmp     r0, #0                              \n"
"   beq     3f                                  \n"
"   mov     r1, #0xff                           \n"
"   str     r1, [r0, #0x7fc]                    \n" /* clean and drop L2 */
"   mov     r2, #0x100000                       \n"
"1: ldr     r1, [r0, #0x7fc]                    \n"
"   tst     r1, #0xff                           \n"
"   beq     2f                                  \n"
"   subs    r2, r2, #1                          \n"
"   bne     1b                                  \n"
"   mvn     r0, #0                              \n"
"   bx      lr                                  \n"
"2: str     r3, [r0, #0x730]                    \n" /* drain its buffers */
"   mov     r2, #0x100000                       \n"
"1: ldr     r1, [r0, #0x730]                    \n"
"   tst     r1, #1                              \n"
"   beq     2f                                  \n"
"   subs    r2, r2, #1                          \n"
"   bne     1b                                  \n"
"   mvn     r0, #0                              \n"
"   bx      lr                                  \n"
"2: str     r3, [r0, #0x100]                    \n" /* off */
"3: mrs     r1, cpsr                            \n"
"   cpsid   aif                                 \n"
"   mcr     p15, 0, r3, c7, c5, 0               \n" /* drop L1 I, 4 times: */
"   mcr     p15, 0, r3, c7, c5, 0               \n" /* an erratum of the */
"   mcr     p15, 0, r3, c7, c5, 0               \n" /* ARM1176 */
"   mcr     p15, 0, r3, c7, c5, 0               \n"
"   msr     cpsr_cx, r1                         \n"
"   .rept   11                                  \n"
"   nop                                         \n"
"   .endr                                       \n"
"   mcr     p15, 0, r3, c7, c10, 4              \n"
"   mcr     p15, 0, r3, c7, c0, 4               \n" /* asleep */
"   nop                                         \n"
"   nop                                         \n"
"   mov     r0, #0                              \n"
"   bx      lr                                  \n"
"   .size   sleep_wfi, . - sleep_wfi            \n"
"   .previous                                   \n"
);

/* Once. Interrupts are off in the CPU, that doesn't stop them from waking. */
static bool sleep_once(enum imx37_sleep_level level, const struct lp_regs *found)
{
    struct lp_regs regs = lp_for_level(level, *found);

    if (level >= SLEEP_WAIT)
    {
        /* tzic_enable_wake (kernel 0xc003431c): what is enabled may wake.
         * Reads 0 when it isn't ready for it, and must not go on then. */
        TZIC_DSMINT = 1;
        if (TZIC_DSMINT == 0)
            return false;
        for (int i = 0; i < TZIC_NUM_INTS / 32; i++)
            TZIC_WAKEUP(i) = TZIC_ENSET(i);
    }

    lp_write(&regs);
    /* Linux leaves the L2 on in STOP too. Whether it keeps its contents then is
     * not known, so nothing may be in it. In WAIT it does. */
    bool l2 = level == SLEEP_STOP &&
              (REG32(L2CC_BASE_ADDR + L2_CACHE_CTL_REG) & 1);
    int rc = sleep_wfi(l2 ? L2CC_BASE_ADDR : 0);
    if (level >= SLEEP_WAIT)
        TZIC_DSMINT = 0;
    lp_write(found);
    if (l2 && rc == 0)
        l2_enable();
    return rc == 0;
}

/** All of it **/

/* While asleep only these reach the CPU. Everything is put back later. */
struct saved
{
    uint32_t enabled[TZIC_NUM_INTS / 32];
    uint32_t icr[NUM_PINS], imr[NUM_PINS];
    uint32_t gpt_ir, gpt_ocr2;
    uint32_t alarm, lpcr;
    struct lp_regs lp;
};

static void enable_wake_int(int irq)
{
    TZIC_ENSET(irq / 32) = 1u << (irq % 32);
}

static void prepare(struct saved *s, bool clock, bool timer)
{
    for (int i = 0; i < TZIC_NUM_INTS / 32; i++)
    {
        s->enabled[i] = TZIC_ENSET(i);
        TZIC_ENCLEAR(i) = 0xffffffff;
    }

    for (int i = 0; i < NUM_PINS; i++)
    {
        int port = wake_pins[i].port, pin = wake_pins[i].pin;
        int shift = (pin - 16) * 2;
        s->icr[i] = PORT_REG(port, GPIO_ICR2);
        s->imr[i] = PORT_REG(port, GPIO_IMR);
        /* High level: unlike an edge that needs no clock to be noticed */
        PORT_REG(port, GPIO_ICR2) = (s->icr[i] & ~(3u << shift)) |
                                    (uint32_t)GPIO_INT_HIGH_LEVEL << shift;
        PORT_REG(port, GPIO_ISR) = 1u << pin;
        PORT_REG(port, GPIO_IMR) = 1u << pin;
        enable_wake_int(INT_GPIO1_HIGH + (port - 1) * 2);
    }

    s->gpt_ir = GPT_IR;
    s->gpt_ocr2 = GPT_OCR2;
    GPT_IR = 0; /* no tick */
    if (timer)
        enable_wake_int(INT_GPT);

    s->alarm = SRTC_LPSAR;
    s->lpcr = SRTC_LPCR;
    if (clock)
        enable_wake_int(INT_SRTC_NTZ);

    s->lp = lp_read();
}

static void put_back(const struct saved *s)
{
    lp_write(&s->lp);

    SRTC_LPCR = s->lpcr;
    srtc_sync();
    SRTC_LPSAR = s->alarm;
    srtc_sync();
    SRTC_LPSR = LPSR_ALP;
    srtc_sync();

    /* The timer went on, or not: both alarms can be far behind it, and half an
     * hour behind looks like ahead. Start the tick afresh. A user timer, if
     * there is one, fires now. */
    GPT_OCR1 = GPTCNT + 1000000 / HZ;
    GPT_OCR2 = s->gpt_ir & GPT_OF2 ? GPTCNT + 1000 : s->gpt_ocr2;
    GPT_SR = GPT_OF1 | GPT_OF2;
    GPT_IR = s->gpt_ir;

    for (int i = 0; i < NUM_PINS; i++)
    {
        int port = wake_pins[i].port;
        PORT_REG(port, GPIO_IMR) = s->imr[i];
        PORT_REG(port, GPIO_ICR2) = s->icr[i];
        PORT_REG(port, GPIO_ISR) = 1u << wake_pins[i].pin;
    }

    for (int i = 0; i < TZIC_NUM_INTS / 32; i++)
    {
        TZIC_ENCLEAR(i) = 0xffffffff;
        TZIC_ENSET(i) = s->enabled[i];
    }
}

/* The status bit also tells of a press that is over already */
static bool pin_woke(int n)
{
    int port = wake_pins[n].port;
    return ((PORT_REG(port, GPIO_ISR) | PORT_REG(port, GPIO_PSR)) >>
            wake_pins[n].pin) & 1;
}

/* Seconds until the watchdog bites, 0 = off or no help at this level */
static unsigned int watchdog_seconds(enum imx37_sleep_level level)
{
    uint32_t wcr = WDOG_WCR;

    if (!(wcr & WCR_WDE) || (level > SLEEP_DOZE && (wcr & WCR_WDZST)))
        return 0;
    return ((wcr >> 8) + 1) / 2;
}

/* RAM must refresh itself while the memory controller has no clock. That is
 * set up by MBoot, and the CCM tells the controller when (EMI handshake). */
static bool ram_ready_for_stop(void)
{
    return ESDCTL0 == ESDCTL0_MBOOT && ESDCFG0 == ESDCFG0_MBOOT &&
           !(CCM_CLPCR & CLPCR_BYPASS_EMI) && !(CCM_CCDR & CCDR_EMI_HS_MASK);
}

static enum imx37_wake may_sleep(enum imx37_sleep_level level)
{
    if (level < SLEEP_DOZE || level > SLEEP_STOP)
        return SLEEP_BAD_LEVEL;

    int status = pmu_read(AS3514_IRQ_ENRD0, 0);
    if (status < 0 || !pmu_identified())
        return SLEEP_PMU_ERROR;
    if ((status & CHG_STATUS) || gpio_read(1, 26))
        return SLEEP_EXTERNAL_POWER;
    if (button_read_device() != BUTTON_NONE)
        return SLEEP_BUTTON_HELD;
    if (watchdog_seconds(level) < 10)
        return SLEEP_WATCHDOG;
    if (level == SLEEP_STOP && !ram_ready_for_stop())
        return SLEEP_RAM_SETUP;
    return 0;
}

static void log_registers(const char *when)
{
    ramlog_printf("sleep: %s: LPC %lx CLPCR %lx PGR %lx SRPGC %lx EMPGC %lx %lx",
                  when, (unsigned long)PLAT_LPC, (unsigned long)CCM_CLPCR,
                  (unsigned long)GPC_PGR, (unsigned long)SRPGC_ARM,
                  (unsigned long)EMPGC0_ARM, (unsigned long)EMPGC1_ARM);
    ramlog_printf("sleep: WCR %x CCDR %lx ESDCTL %lx %lx %lx", WDOG_WCR,
                  (unsigned long)CCM_CCDR, (unsigned long)ESDCTL0,
                  (unsigned long)ESDCFG0, (unsigned long)ESDMISC);
    for (int i = 0; i < 6; i++)
        ramlog_printf("sleep: CCGR%d %08lx", i,
                      (unsigned long)REG32(CCM_BASE_ADDR + 0x88 + 4 * i));
}

static enum imx37_wake sleep_rounds(enum imx37_sleep_level level,
                                    unsigned int max_seconds,
                                    bool (*check)(void),
                                    const struct lp_regs *lp, bool clock,
                                    struct imx37_sleep_info *info)
{
    /* Half the watchdog's time. It can't be stopped, and brings the player
     * back if waking up fails. */
    unsigned int period = watchdog_seconds(level) / 2;
    uint32_t start = clock ? srtc_seconds() : 0;
    unsigned int idle_rounds = 0, checked = 0, unchecked = 0;
    uint64_t us = 0;

    while (1)
    {
        unsigned int left = period;
        if (max_seconds)
            left = MIN(left, max_seconds - info->seconds);

        wdt_feed();
        uint32_t before = GPTCNT;
        if (clock)
            srtc_alarm(left);
        if (level != SLEEP_STOP)
        {
            /* In case the clock's alarm doesn't wake */
            GPT_OCR2 = before + (left + 1) * 1000000;
            GPT_SR = GPT_OF2;
            GPT_IR = GPT_OF2;
        }

        if (!sleep_once(level, lp))
            return SLEEP_NOT_READY;

        wdt_feed();
        us += GPTCNT - before;
        info->rounds++;
        info->timer_ms = us / 1000;
        info->seconds = clock ? srtc_seconds() - start : us / 1000000;

        if (pin_woke(0))
            return WAKE_BUTTON;
        if (pin_woke(1))
            return WAKE_EXTERNAL_POWER;

        if (clock && srtc_alarm_came())
            info->clock_alarms++, idle_rounds = 0;
        else if (level != SLEEP_STOP && (GPT_SR & GPT_OF2))
            info->timer_alarms++, idle_rounds = 0;
        else
        {
            info->spurious++;
            if (++idle_rounds >= 100)
            {
                ramlog_printf("sleep: pending %lx %lx %lx %lx",
                              (unsigned long)TZIC_PND(0),
                              (unsigned long)TZIC_PND(1),
                              (unsigned long)TZIC_PND(2),
                              (unsigned long)TZIC_PND(3));
                return WAKE_UNKNOWN;
            }
        }

        if (max_seconds && info->seconds >= max_seconds)
            return WAKE_TIME;

        /* A round is at most 64 s, so this is well within 10 minutes. The
         * clock could be wrong, the rounds can't. */
        if (check && (info->seconds - checked >= SLEEP_CHECK_SECONDS ||
                      ++unchecked >= SLEEP_CHECK_ROUNDS))
        {
            wdt_feed();
            checked = info->seconds;
            unchecked = 0;
            info->checks++;
            if (!check())
                return WAKE_CHECK;
        }
    }
}

enum imx37_wake imx37_sleep(enum imx37_sleep_level level,
                            unsigned int max_seconds, bool (*check)(void),
                            struct imx37_sleep_info *info)
{
    struct imx37_sleep_info own;
    struct saved saved;

    if (!info)
        info = &own;
    memset(info, 0, sizeof (*info));

    enum imx37_wake wake = may_sleep(level);
    if (wake < 0)
    {
        ramlog_printf("sleep: level %d refused: %s", level,
                      imx37_wake_name(wake));
        return wake;
    }

    ramlog_printf("sleep: level %d, at most %u s", level, max_seconds);
#ifdef BOOTLOADER
    audio_ypr0n_mute(true);     /* the sound was never set up */
#else
    audio_ypr0n_close();
#endif
    backlight_hw_off();         /* and the screen */
    ccm_gate(CG_RTC, true);
    ccm_gate(CG_GPC_DVFS, true); /* as arch_idle (kernel 0xc0023b8c), the
                                  * suspend code doesn't */
    ascodec_lock();             /* no transfer may be under way */
    int oldlevel = disable_irq_save();

    /* Switching the screen off took time */
    wake = gpio_read(1, 26) ? SLEEP_EXTERNAL_POWER :
           button_read_device() != BUTTON_NONE ? SLEEP_BUTTON_HELD : 0;
    bool clock = SRTC_LPCR & LPCR_EN_LP;
    if (wake >= 0)
    {
        prepare(&saved, clock, level != SLEEP_STOP);
        wdt_feed();
        if (level == SLEEP_STOP && !(clock && srtc_alarm_works()))
            wake = SLEEP_NO_ALARM;
        else
        {
            log_registers("before");
            wake = sleep_rounds(level, max_seconds, check, &saved.lp, clock, info);
        }
        put_back(&saved);
    }

    restore_irq(oldlevel);
    ascodec_unlock();
    log_registers("after");     /* reads the GPC, so before its clock goes */
    ccm_gate(CG_GPC_DVFS, false);
    ccm_gate(CG_RTC, false);
    ramlog_printf("sleep: %s, %u s, timer %u ms, %u rounds, %u clock, %u timer, "
                  "%u spurious, %u checks", imx37_wake_name(wake), info->seconds,
                  info->timer_ms, info->rounds, info->clock_alarms,
                  info->timer_alarms, info->spurious, info->checks);

    if (wake == WAKE_CHECK)
        return wake;
    backlight_hw_on();

    /* The press that woke is not meant for anybody. Not for ever: holding the
     * button is also a way to reset. */
    for (int i = 0; i < 250 && button_read_device() != BUTTON_NONE; i++)
    {
        wdt_feed();
        sleep(HZ / 50);
    }
    sleep(HZ / 10);
    button_clear_queue();
    return wake;
}

const char *imx37_wake_name(enum imx37_wake wake)
{
    switch (wake)
    {
    case WAKE_BUTTON:           return "Power button";
    case WAKE_EXTERNAL_POWER:   return "external power";
    case WAKE_TIME:             return "time is over";
    case WAKE_CHECK:            return "check failed";
    case WAKE_UNKNOWN:          return "unknown reason";
    case SLEEP_EXTERNAL_POWER:  return "external power present";
    case SLEEP_BUTTON_HELD:     return "a button is held";
    case SLEEP_PMU_ERROR:       return "power chip doesn't answer";
    case SLEEP_WATCHDOG:        return "watchdog not running";
    case SLEEP_RAM_SETUP:       return "memory setup is different";
    case SLEEP_NO_ALARM:        return "clock alarm doesn't work";
    case SLEEP_NOT_READY:       return "chip not ready to sleep";
    default:                    return "no such level";
    }
}
