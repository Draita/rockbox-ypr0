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
#ifdef BOOTLOADER
/* Bit 0: the core was without power. A guess: the BSP names such a register
 * for the IPU and the VPU, 0xc behind the control register, but not for the
 * core. So only the test program reads it, and nothing ever writes it. */
#define SRPGC_ARM_STATUS    REG32(GPC_BASE_ADDR + 0x2ac)
#endif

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

/** What the registers said, for the log **/
struct probe
{
    uint32_t gpt, power_isr, power_psr, cable_isr, cable_psr, pending[4];
    uint32_t core_status;
    uint64_t clock;
};
static struct probe before_wait, after_wait;
static struct { uint32_t lpc, clpcr, pgr, srpgc, empgc1; } while_asleep;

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

#ifdef BOOTLOADER
/* Stage 5 only: STOP with VSTBY, exactly the 0x740 of mode 4 in Linux
 * (0xc0023aac). No voltage is written: the chip lowers its own request when the
 * clocks have stopped, and takes it back before they start again. */
static bool lower_voltage;
#else
#define lower_voltage false
#endif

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
        if (lower_voltage)
            regs.clpcr |= CLPCR_VSTBY;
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
"2: str     r3, [r0, #0x100]                    \n" /* off, but not at */
"   mov     r2, #0x100000                       \n" /* once: wait for it */
"1: ldr     r1, [r0, #0x100]                    \n"
"   tst     r1, #1                              \n"
"   beq     3f                                  \n"
"   subs    r2, r2, #1                          \n"
"   bne     1b                                  \n"
"   mov     r1, #1                              \n" /* then leave it on */
"   str     r1, [r0, #0x100]                    \n"
"   mvn     r0, #0                              \n"
"   bx      lr                                  \n"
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

static uint64_t srtc_ticks(void);

/* The timer first, that is what counts */
static void take_probe(struct probe *p)
{
    p->gpt = GPTCNT;
    p->power_isr = PORT_REG(2, GPIO_ISR);
    p->power_psr = PORT_REG(2, GPIO_PSR);
    p->cable_isr = PORT_REG(1, GPIO_ISR);
    p->cable_psr = PORT_REG(1, GPIO_PSR);
    for (int i = 0; i < 4; i++)
        p->pending[i] = TZIC_PND(i);
    p->clock = srtc_ticks();
#ifdef BOOTLOADER
    p->core_status = SRPGC_ARM_STATUS;
#endif
}

/* crt0.S */
extern volatile uint32_t abort_wanted, aborts_taken, abort_status;

/* An abort that is pending ends every WFI at once, also when it is masked as it
 * always is here. None is expected: take it, and say so in the log. There is no
 * address, the CPU doesn't know it for an imprecise abort. */
static void take_abort(const char *when)
{
    static unsigned int logged;
    uint32_t before = aborts_taken, cpsr;

    if (!(cpu_pending() & CPU_PENDING_ABORT))
        return;

    abort_wanted = 1;
    asm volatile (
        "mrs %0, cpsr               \n"
        "cpsie a                    \n"
        "nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n"
        "msr cpsr_cx, %0            \n"
        : "=&r"(cpsr) : : "memory");
    abort_wanted = 0;
    if (logged++ < 20)
        ramlog_printf("sleep: ABORT %s the wait, %staken, status %lx", when,
                      aborts_taken == before ? "not " : "",
                      (unsigned long)abort_status);
}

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
    while_asleep.lpc = PLAT_LPC;
    while_asleep.clpcr = CCM_CLPCR;
    while_asleep.pgr = GPC_PGR;
    while_asleep.srpgc = SRPGC_ARM;
    while_asleep.empgc1 = EMPGC1_ARM;
    /* Linux leaves the L2 on in both. Whether it keeps its contents without
     * power (EMPGC1) is not known, so nothing may be in it. */
    bool l2 = level >= SLEEP_WAIT &&
              (REG32(L2CC_BASE_ADDR + L2_CACHE_CTL_REG) & 1);
    take_probe(&before_wait);
    take_abort("before");
    int rc = sleep_wfi(l2 ? L2CC_BASE_ADDR : 0);
    take_probe(&after_wait);
    if (level >= SLEEP_WAIT)
        TZIC_DSMINT = 0;
    lp_write(found);
    if (l2 && rc == 0 && !l2_enable())
        ramlog_puts("sleep: L2 cache doesn't come back");
    take_abort("after");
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

/* The same with the part below the seconds: 32768 per second */
static uint64_t srtc_ticks(void)
{
    uint32_t high = SRTC_LPSCMR, low = SRTC_LPSCLR;

    for (int i = 0; i < 10; i++)
    {
        uint32_t high2 = SRTC_LPSCMR, low2 = SRTC_LPSCLR;
        if (high2 == high && low2 == low)
            break;
        high = high2;
        low = low2;
    }
    return (uint64_t)high << 15 | low >> 17;
}

/* Comes after more than seconds - 1. At least 2: with 1 the second could be
 * over before the alarm is set, and nothing would wake STOP any more. */
static void srtc_alarm(unsigned int seconds)
{
    seconds = MAX(seconds, 2);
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

/* Everything but the two pins, see arm_pins() */
static void prepare(struct saved *s, bool clock)
{
    for (int i = 0; i < TZIC_NUM_INTS / 32; i++)
    {
        s->enabled[i] = TZIC_ENSET(i);
        TZIC_ENCLEAR(i) = 0xffffffff;
    }

    for (int i = 0; i < NUM_PINS; i++)
    {
        s->icr[i] = PORT_REG(wake_pins[i].port, GPIO_ICR2);
        s->imr[i] = PORT_REG(wake_pins[i].port, GPIO_IMR);
    }

    s->gpt_ir = GPT_IR;
    s->gpt_ocr2 = GPT_OCR2;
    GPT_IR = 0; /* no tick */
    enable_wake_int(INT_GPT);   /* in STOP it has no clock */

    s->alarm = SRTC_LPSAR;
    s->lpcr = SRTC_LPCR;
    if (clock)
        enable_wake_int(INT_SRTC_NTZ);

    s->lp = lp_read();
}

/* From here on a press of Power is remembered until pin_woke() looks. So this
 * is the last thing before sleep: what was pressed while the clock's alarm was
 * tested is over, or seen by the caller. */
static void arm_pins(const struct saved *s)
{
    for (int i = 0; i < NUM_PINS; i++)
    {
        int port = wake_pins[i].port, pin = wake_pins[i].pin;
        int shift = (pin - 16) * 2;
        /* High level: unlike an edge that needs no clock to be noticed */
        PORT_REG(port, GPIO_ICR2) = (s->icr[i] & ~(3u << shift)) |
                                    (uint32_t)GPIO_INT_HIGH_LEVEL << shift;
        PORT_REG(port, GPIO_ISR) = 1u << pin;
        PORT_REG(port, GPIO_IMR) = 1u << pin;
        enable_wake_int(INT_GPIO1_HIGH + (port - 1) * 2);
    }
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
#if !defined(BOOTLOADER) && !defined(YPR0N_DEEPSLEEP)
    if (level == SLEEP_STOP)    /* failed its test on the player */
        return SLEEP_BAD_LEVEL;
#endif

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
    /* A PLL that doesn't lock may keep the chip from waking up */
    if (level > SLEEP_DOZE && cpu_frequency != CPU_FREQ)
        return SLEEP_CPU_CLOCK;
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
    ramlog_printf("sleep: CCGR %08lx %08lx %08lx %08lx %08lx %08lx",
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x88),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x8c),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x90),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x94),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x98),
                  (unsigned long)REG32(CCM_BASE_ADDR + 0x9c));
}

static void log_probe(const char *when, const struct probe *p)
{
    ramlog_printf("sleep: %s: GPT %lu SRTC %lu+%lu Power %d %d cable %d %d "
                  "pending %lx %lx %lx %lx core %lx", when,
                  (unsigned long)p->gpt, (unsigned long)(p->clock >> 15),
                  (unsigned long)(p->clock & 0x7fff),
                  (int)(p->power_isr >> 16 & 1), (int)(p->power_psr >> 16 & 1),
                  (int)(p->cable_isr >> 26 & 1), (int)(p->cable_psr >> 26 & 1),
                  (unsigned long)p->pending[0], (unsigned long)p->pending[1],
                  (unsigned long)p->pending[2], (unsigned long)p->pending[3],
                  (unsigned long)p->core_status);
}

/* The first round and the last: two days have thousands */
static void log_round(const char *which, uint64_t clock_after)
{
    ramlog_printf("sleep: %s round, asleep: LPC %lx CLPCR %lx PGR %lx SRPGC %lx "
                  "EMPGC1 %lx", which, (unsigned long)while_asleep.lpc,
                  (unsigned long)while_asleep.clpcr,
                  (unsigned long)while_asleep.pgr,
                  (unsigned long)while_asleep.srpgc,
                  (unsigned long)while_asleep.empgc1);
    log_probe("before", &before_wait);
    log_probe("after", &after_wait);
    ramlog_printf("sleep: SRTC 1 ms later %lu+%lu",
                  (unsigned long)(clock_after >> 15),
                  (unsigned long)(clock_after & 0x7fff));
}

/* The SRTC goes on in every level. The GPT stands still only when the clocks
 * were off, so then it knows next to nothing of the time asleep. */
static enum imx37_slept judge(enum imx37_sleep_level level, uint64_t clock_ms,
                              uint64_t gpt_us, unsigned int rounds)
{
    if (clock_ms < SLEPT_LEAST_MS)
        return SLEPT_TOO_SHORT;
    if (level == SLEEP_STOP)
        return gpt_us < (uint64_t)rounds * 100000 && gpt_us / 100 < clock_ms ?
               SLEPT_YES : SLEPT_CLOCKS_RAN;

    int64_t difference = (int64_t)(gpt_us / 1000) - (int64_t)clock_ms;
    int64_t allowed = 1500 + clock_ms / 1000;
    return difference < allowed && -difference < allowed ? SLEPT_YES :
                                                           SLEPT_CLOCKS_DIFFER;
}

/* Adds to info->seconds, all else in info is about this level only */
static enum imx37_wake sleep_rounds(enum imx37_sleep_level level,
                                    unsigned int max_seconds,
                                    bool (*check)(void),
                                    const struct lp_regs *lp, bool clock,
                                    struct imx37_sleep_info *info)
{
    /* Half the watchdog's time. It can't be stopped, and brings the player
     * back if waking up fails. */
    const unsigned int period = watchdog_seconds(level) / 2;
    const unsigned int seconds_before = info->seconds;
    unsigned int idle_rounds = 0, checked = info->seconds, unchecked = 0;
    unsigned int quick = 0;             /* returns at once, in a row */
    uint32_t quick_since = 0;
    uint64_t gpt_us = 0, ticks = 0, last = clock ? srtc_ticks() : 0;
    enum imx37_wake wake = 0;

    memset(info, 0, sizeof (*info));
    info->seconds = seconds_before;
    info->level = level;
    info->late_us = -1;
    memset(&before_wait, 0, sizeof (before_wait));
    memset(&after_wait, 0, sizeof (after_wait));

    while (!wake)
    {
        unsigned int left = period;
        if (max_seconds)
            left = MIN(left, max_seconds - info->seconds);

        /* The timer is there in case the clock's alarm doesn't wake. In the
         * first round it comes first: how late the core is back then tells if
         * it was switched off. */
        bool timer_first = level != SLEEP_STOP && (!clock || info->rounds == 0);

        wdt_feed();
        if (clock)
            srtc_alarm(left + (timer_first ? 2 : 0));
        if (level != SLEEP_STOP)
        {
            GPT_OCR2 = GPTCNT + (left + (timer_first ? 0 : 2)) * 1000000;
            GPT_SR = GPT_OF2;
            GPT_IR = GPT_OF2;
        }

        if (!sleep_once(level, lp))
        {
            wake = SLEEP_NOT_READY;
            break;
        }

        wdt_feed();
        uint32_t round_us = after_wait.gpt - before_wait.gpt;
        gpt_us += round_us;
        info->rounds++;
        info->timer_ms = gpt_us / 1000;

        /* The clock's registers may be a few of its periods behind */
        udelay(1000);
        uint64_t now = clock ? srtc_ticks() : 0;
        uint64_t step = now - last;
        last = now;
        /* A round can't be longer than its alarm, nor shorter than the timer
         * says. The time decides about switching off, so don't believe it. */
        if (!clock || step > (uint64_t)(left + 5) << 15 ||
            step + (5 << 15) < ((uint64_t)round_us << 15) / 1000000)
        {
            info->clock_errors += clock;
            step = level == SLEEP_STOP ? (uint64_t)left << 15 :
                                         ((uint64_t)round_us << 15) / 1000000;
        }
        ticks += step;
        info->seconds = seconds_before + (ticks >> 15);

        bool clock_came = clock && srtc_alarm_came();
        bool timer_came = level != SLEEP_STOP && (GPT_SR & GPT_OF2);
        if (timer_came && !clock_came && info->late_us < 0)
            info->late_us = after_wait.gpt - GPT_OCR2;
        if (info->rounds == 1)
            log_round("first", now);

        if (pin_woke(0))
            wake = WAKE_BUTTON;
        else if (pin_woke(1))
            wake = WAKE_EXTERNAL_POWER;
        else if (clock_came)
            info->clock_alarms++, idle_rounds = 0;
        else if (timer_came)
            info->timer_alarms++, idle_rounds = 0;
        else
        {
            info->spurious++;
            if (++idle_rounds >= 100)
                wake = WAKE_UNKNOWN;
        }

        /* A wait that returns at once is no sleep, whatever the alarms say:
         * 100 such returns in a row, or 2 seconds of them, and this level
         * gives up. The rest of Rockbox goes on, with a line in the log. */
        if (!wake && round_us < 1000)
        {
            if (quick++ == 0)
                quick_since = before_wait.gpt;
            if (quick >= 100 || after_wait.gpt - quick_since >= 2000000)
            {
                ramlog_printf("sleep: the wait returned at once %u times in a row, giving up", quick);
                wake = WAKE_UNKNOWN;
            }
        }
        else
            quick = 0;

        if (!wake && max_seconds && info->seconds >= max_seconds)
            wake = WAKE_TIME;

        /* A round is at most 64 s, so this is well within 10 minutes. The
         * clock could be wrong, the rounds can't. */
        if (!wake && check && (info->seconds - checked >= SLEEP_CHECK_SECONDS ||
                               ++unchecked >= SLEEP_CHECK_ROUNDS))
        {
            wdt_feed();
            checked = info->seconds;
            unchecked = 0;
            info->checks++;
            if (!check())
                wake = WAKE_CHECK;
        }
    }

    if (info->rounds > 1)
        log_round("last", last);
#ifdef BOOTLOADER
    /* Set before already says nothing */
    info->core_was_off = !(before_wait.core_status & 1) &&
                         (after_wait.core_status & 1);
#endif
    info->slept = clock ? judge(level, ticks * 1000 >> 15, gpt_us, info->rounds)
                        : SLEPT_NO_CLOCK;
    ramlog_printf("sleep: level %d: %s, %u s, timer %u ms, %u rounds, %u clock, "
                  "%u timer, %u spurious, %u checks", level,
                  imx37_wake_name(wake), info->seconds, info->timer_ms,
                  info->rounds, info->clock_alarms, info->timer_alarms,
                  info->spurious, info->checks);
    ramlog_printf("sleep: %s, core back after %d us, %u clock errors",
                  imx37_slept_name(info->slept), info->late_us,
                  info->clock_errors);
    return wake;
}

/* The level's own fault: another one may still work */
static bool level_failed(enum imx37_wake wake)
{
    return wake == SLEEP_WATCHDOG || wake == SLEEP_RAM_SETUP ||
           wake == SLEEP_NO_ALARM || wake == SLEEP_NOT_READY ||
           wake == SLEEP_CPU_CLOCK ||
           wake == WAKE_UNKNOWN;
}

static enum imx37_wake button_or_cable(void)
{
    return gpio_read(1, 26) ? SLEEP_EXTERNAL_POWER :
           button_read_device() != BUTTON_NONE ? SLEEP_BUTTON_HELD : 0;
}

enum imx37_wake imx37_sleep(enum imx37_sleep_level level, bool fall_back,
                            unsigned int max_seconds, bool (*check)(void),
                            struct imx37_sleep_info *info)
{
    struct imx37_sleep_info own;
    struct saved saved;

    if (!info)
        info = &own;
    memset(info, 0, sizeof (*info));

    enum imx37_wake wake = may_sleep(level);
    if (fall_back && level > SLEEP_DOZE && level_failed(wake))
    {
        ramlog_printf("sleep: level %d refused: %s. Level 1 instead", level,
                      imx37_wake_name(wake));
        level = SLEEP_DOZE;
        wake = may_sleep(level);
    }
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

    wake = button_or_cable();   /* switching the screen off took time */
    bool clock = SRTC_LPCR & LPCR_EN_LP;
    if (wake >= 0)
    {
        prepare(&saved, clock);
        wdt_feed();
        if (level == SLEEP_STOP && !(clock && srtc_alarm_works()))
        {
            wake = SLEEP_NO_ALARM;
            /* The timer counts for level 1 then. A late alarm must not wake. */
            clock = false;
            TZIC_ENCLEAR(INT_SRTC_NTZ / 32) = 1u << (INT_SRTC_NTZ % 32);
        }
        log_registers("before");

        /* The alarm's test took 2 seconds, so look at the buttons again. A tap
         * that is over by now is forgotten. */
        arm_pins(&saved);
        enum imx37_wake now = button_or_cable();
        if (now < 0)
            wake = now;
        else
        {
            if (wake >= 0)
                wake = sleep_rounds(level, max_seconds, check, &saved.lp, clock,
                                    info);
            if (fall_back && level > SLEEP_DOZE && level_failed(wake))
            {
                ramlog_printf("sleep: level %d failed: %s. Level 1 instead",
                              level, imx37_wake_name(wake));
                level = SLEEP_DOZE;
                wake = sleep_rounds(level, max_seconds, check, &saved.lp, clock,
                                    info);
            }
        }
        put_back(&saved);
    }

    restore_irq(oldlevel);
    ascodec_unlock();
    log_registers("after");     /* reads the GPC, so before its clock goes */
    ccm_gate(CG_GPC_DVFS, false);
    ccm_gate(CG_RTC, false);
    ramlog_printf("sleep: end: %s, %u s", imx37_wake_name(wake), info->seconds);

    if (wake == WAKE_CHECK || wake == WAKE_TIME)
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

const char *imx37_slept_name(enum imx37_slept slept)
{
    switch (slept)
    {
    case SLEPT_YES:             return "really slept";
    case SLEPT_CLOCKS_RAN:      return "only waited, the clocks ran on";
    case SLEPT_CLOCKS_DIFFER:   return "clock and timer differ";
    case SLEPT_NO_CLOCK:        return "no clock to prove the sleep";
    default:                    return "too short to prove a sleep";
    }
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
    case SLEEP_CPU_CLOCK:       return "processor clock is different";
    default:                    return "no such level";
    }
}

#ifdef BOOTLOADER
/** Stage 5 of the test program **/
#include "backlight.h"
#include "lcd.h"
#include "lcd-target.h"
#include "power.h"
#include "powermgmt.h"
#include "console-ypr0n.h"
#include "../../../../bootloader/ypr0n-stages.h"

#define CLOCK_SECONDS   20  /* part 1: nobody presses anything */
#define POWER_SECONDS   45  /* part 2: at most */
#define OFF_SECONDS     90  /* instead of Rockbox's 2 days. Two rounds. */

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
