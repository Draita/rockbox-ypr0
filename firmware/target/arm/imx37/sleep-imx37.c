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
#define TZIC_PND(n)         REG32(TZIC_BASE_ADDR + 0xd00 + 4 * (n))
#define TZIC_WAKEUP(n)      REG32(TZIC_BASE_ADDR + 0xe00 + 4 * (n))

#define IPU_CONF            REG32(IPU_REG_BASE_ADDR)  /* its parts that run */

#define GPT_SR              REG32(GPT1_BASE_ADDR + 0x08)
#define GPT_IR              REG32(GPT1_BASE_ADDR + 0x0c)
#define GPT_OCR1            REG32(GPT1_BASE_ADDR + 0x10)
#define GPT_OCR2            REG32(GPT1_BASE_ADDR + 0x14)
#define GPT_OF1             (1 << 0)
#define GPT_OF2             (1 << 1)

#define SRTC_LPSCMR         REG32(SRTC_BASE_ADDR + 0x00)    /* seconds */
#define SRTC_LPSCLR         REG32(SRTC_BASE_ADDR + 0x04)    /* bits 31-17 */
#define SRTC_LPSAR          REG32(SRTC_BASE_ADDR + 0x08)
#define SRTC_LPCR           REG32(SRTC_BASE_ADDR + 0x10)
#define LPCR_EN_LP          (1 << 3)
#define LPCR_ALARM          (1 << 4 | 1 << 7)   /* WAE and ALP */
#define SRTC_LPSR           REG32(SRTC_BASE_ADDR + 0x14)
#define LPSR_ALP            (1 << 3)
#define SRTC_LPPDR          REG32(SRTC_BASE_ADDR + 0x18)
#define LPPDR_INIT          0x41736166  /* for the detection of power glitches */
#define SRTC_HPISR          REG32(SRTC_BASE_ADDR + 0x34)
#define HPISR_WPLP          (1 << 21)           /* write still on its way */

#define WDOG_WCR            REG16(WDOG1_BASE_ADDR + 0)
#define WCR_WDZST           (1 << 0)            /* stands still in low power */
#define WCR_WDE             (1 << 2)

#define ESDCTL0             REG32(ESDCTL_BASE_ADDR + 0x00)
#define ESDCFG0             REG32(ESDCTL_BASE_ADDR + 0x04)
#define ESDMISC             REG32(ESDCTL_BASE_ADDR + 0x10)
/* As MBoot sets them, at 0x74c and 0x754 */
#define ESDCTL0_MBOOT       0xb2124000
#define ESDCFG0_MBOOT       0x101557a8

#define CG_RTC              CCM_GATE(4, 13)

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

/** The clock in the chip (SRTC): 32 kHz, runs always once it was started **/

static void srtc_sync(void)
{
    /* Registers are taken over at 32 kHz */
    for (int i = 0; i < 100 && (SRTC_HPISR & HPISR_WPLP); i++)
        udelay(50);
    udelay(100);
}

static uint32_t srtc_seconds(void)
{
    uint32_t now = SRTC_LPSCMR, again;

    for (int i = 0; i < 10 && (again = SRTC_LPSCMR) != now; i++)
        now = again;
    return now;
}

static void srtc_alarm(unsigned int seconds)
{
    SRTC_LPSAR = srtc_seconds() + seconds;
    srtc_sync();
    SRTC_LPSR = LPSR_ALP;
    srtc_sync();
    SRTC_LPCR |= LPCR_ALARM;
    srtc_sync();
}

static bool srtc_alarm_came(void)
{
    return (SRTC_LPSR & LPSR_ALP) &&
           (TZIC_PND(INT_SRTC_NTZ / 32) & 1u << (INT_SRTC_NTZ % 32));
}

/* As the kernel's mxc_rtc_probe (0xc013d324 to 0xc013d3f4), the way it takes
 * where the chip's fuses don't ask for more: only then is 8 enough. */
int srtc_start(void)
{
    int result = 0;

    ccm_gate(CG_RTC, true);
    if (!(SRTC_LPCR & LPCR_EN_LP))
    {
        SRTC_LPPDR = LPPDR_INIT;
        srtc_sync();
        SRTC_LPSR = ~0u;
        srtc_sync();
        SRTC_LPCR = LPCR_EN_LP;
        srtc_sync();

        /* The part below the seconds changes every 31 us */
        uint32_t was = SRTC_LPSCLR;
        result = -1;
        for (int i = 0; i < 20 && result < 0; i++)
        {
            udelay(100);
            if (SRTC_LPSCLR != was)
                result = 1;
        }
    }
    ccm_gate(CG_RTC, false);
    return result;
}

#ifdef YPR0N_MENU
void srtc_stop(void)
{
    ccm_gate(CG_RTC, true);
    SRTC_LPCR &= ~LPCR_EN_LP;
    srtc_sync();
    ccm_gate(CG_RTC, false);
}
#endif

/* Awake: does the alarm come, and in time? */
static bool srtc_alarm_works(void)
{
    uint32_t start = GPTCNT;

    srtc_alarm(2);
    for (int i = 0; i < 400 && !srtc_alarm_came(); i++)
        udelay(10000);

    uint32_t us = GPTCNT - start;
    bool good = srtc_alarm_came() && us > 900000 && us < 2300000;
    ramlog_printf("sleep: test alarm %s after %lu us", good ? "good" : "BAD",
                  (unsigned long)us);
    return good;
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

#ifdef BOOTLOADER
/** Stage 5 of the test program **/
#include "backlight.h"
#include "lcd.h"
#include "lcd-target.h"
#include "powermgmt.h"
#include "console-ypr0n.h"
#include "../../../../bootloader/ypr0n-stages.h"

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
