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
#ifdef HAVE_NAND_PRESENT
#include "nand.h"
#endif
#include "gpio-imx37.h"
#include "pcm-ypr0n.h"
#include "ramlog.h"
#include "sleep-imx37.h"
#include "marker-ypr0n.h"
#include "blackbox-ypr0n.h"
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
#ifdef BOOTLOADER
/* Bit 0: the core was without power. A guess: the BSP names such a register
 * for the IPU and the VPU, 0xc behind the control register, but not for the
 * core. So only the test program reads it, and nothing ever writes it. */
#define SRPGC_ARM_STATUS    REG32(GPC_BASE_ADDR + 0x2ac)
#endif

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
        /* Linux sets VSTBY as well, this never does: see lp_read() */
        regs.clpcr |= CLPCR_SBYOS | CLPCR_STBY_COUNT;
    }

    return regs;
}

/* Clean the L1 and wait for an interrupt, as v6_flush_kern_cache_all and
 * cpu_v6_do_idle (kernel 0xc00222f0, 0xc0022804). With l2 != 0 the L2 is
 * cleaned and switched off in between, no memory may be written from the first
 * instruction on. Returns 0, or -1 when the L2 didn't answer.
 *
 * The L1 is off meanwhile, as in Linux 3.0's arch_idle for the i.MX31 and 35.
 * Freescale's errata for those (TLSbo65953, ENGcm09472): when the core keeps
 * its clock, the interrupt that ends the wait can spoil a line of the cache.
 * Nothing is known about the i.MX37. In doze it keeps its clock. */
int sleep_wfi(uintptr_t l2);
asm (
"   .section .text.sleep_wfi, \"ax\", %progbits \n"
"   .arm                                        \n"
"   .align  5                                   \n"
"   .global sleep_wfi                           \n"
"   .type   sleep_wfi, %function                \n"
"sleep_wfi:                                     \n"
"   mov     r3, #0                              \n"
"   mrc     p15, 0, r12, c1, c0, 0              \n"
"   bic     r2, r12, #0x1000                    \n" /* L1 I off */
"   bic     r2, r2, #0x0004                     \n" /* L1 D off, its lines */
"   mcr     p15, 0, r2, c1, c0, 0               \n" /* stay until dropped */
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
"   b       9f                                  \n"
"2: str     r3, [r0, #0x730]                    \n" /* drain its buffers */
"   mov     r2, #0x100000                       \n"
"1: ldr     r1, [r0, #0x730]                    \n"
"   tst     r1, #1                              \n"
"   beq     2f                                  \n"
"   subs    r2, r2, #1                          \n"
"   bne     1b                                  \n"
"   b       9f                                  \n"
"2: str     r3, [r0, #0x100]                    \n" /* off, but not at */
"   mov     r2, #0x100000                       \n" /* once: wait for it */
"1: ldr     r1, [r0, #0x100]                    \n"
"   tst     r1, #1                              \n"
"   beq     3f                                  \n"
"   subs    r2, r2, #1                          \n"
"   bne     1b                                  \n"
"   mov     r1, #1                              \n" /* then leave it on */
"   str     r1, [r0, #0x100]                    \n"
"9: mcr     p15, 0, r12, c1, c0, 0              \n" /* L1 on */
"   mcr     p15, 0, r3, c7, c5, 4               \n"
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
"   .rept   7                                   \n"
"   nop                                         \n"
"   .endr                                       \n"
"   mcr     p15, 0, r3, c7, c6, 0               \n" /* drop L1 D: empty, but */
"   mrs     r1, cpsr                            \n" /* perhaps had no power */
"   cpsid   aif                                 \n"
"   mcr     p15, 0, r3, c7, c5, 0               \n" /* and L1 I, as above */
"   mcr     p15, 0, r3, c7, c5, 0               \n"
"   mcr     p15, 0, r3, c7, c5, 0               \n"
"   mcr     p15, 0, r3, c7, c5, 0               \n"
"   msr     cpsr_cx, r1                         \n"
"   .rept   11                                  \n"
"   nop                                         \n"
"   .endr                                       \n"
"   mcr     p15, 0, r12, c1, c0, 0              \n" /* L1 on */
"   mcr     p15, 0, r3, c7, c5, 4               \n"
"   mov     r0, #0                              \n"
"   bx      lr                                  \n"
"   .size   sleep_wfi, . - sleep_wfi            \n"
"   .previous                                   \n"
);


#if (defined(YPR0N_IDLE_WFI_SAFE) || defined(YPR0N_BOX)) && !defined(BOOTLOADER)
/* Idle: nothing to do until the next interrupt. The same wait as in the light
 * sleep, with the L1 caches off around it. That costs some tens of
 * microseconds to clean and fill them again, so only when it may be worth it.
 *
 * Interrupts are off since the scheduler found nothing to do. One that comes
 * in after that ends the wait at once, and is served when core_sleep() lets
 * them in, with the caches on again. system_wfi_is_wait() has set up that only
 * the core stops. */
#define IDLE_LEAST_US   1000

static struct
{
    uint32_t waits, asleep_us, since;
    uint32_t longest_us;
} idle;

static bool far_enough(uint32_t at)
{
    return (int32_t)(at - GPTCNT) >= IDLE_LEAST_US;
}

static bool idle_allowed;

void imx37_idle_allow(bool on)
{
    if (on != idle_allowed)
        ramlog_printf("idle: pauses %s", on ? "on" : "off");
    idle_allowed = on;
}

void imx37_idle(void)
{
    /* With a cable there is no battery to save, and the sound card gets 1000
     * packets a second */
    bool wfi = idle_allowed && !pcm_ypr0n_by_cpu() && !gpio_read(1, 26);
#ifdef HAVE_NAND_PRESENT
    if (nand_working())     /* between two pages of the internal flash */
        return;
#endif

#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    /* Never at 0.85 V */
    if (!cpufreq_idle(wfi))
        return;
#endif
    if (!wfi || !(GPT_IR & GPT_OF1) || !far_enough(GPT_OCR1) ||
        ((GPT_IR & GPT_OF2) && !far_enough(GPT_OCR2)))
        return;

    volatile uint32_t *mark = (uint32_t *)UNCACHED_ADDR(PAUSE_ADDR);
    uint32_t start = GPTCNT;
    *mark = PAUSE_MAGIC;
    sleep_wfi(0);
    *mark = 0;
    uint32_t us = GPTCNT - start;

    idle.waits++;
    idle.asleep_us += us;
    if (us > idle.longest_us)
        idle.longest_us = us;
}

/* After each playback and before each sleep. Counts wrap after 71 minutes. */
void imx37_idle_log(void)
{
    int oldlevel = disable_irq_save();
    uint32_t now = GPTCNT, ms = (now - idle.since) / 1000;
    uint32_t waits = idle.waits, asleep = idle.asleep_us / 1000;
    uint32_t longest = idle.longest_us;
    memset(&idle, 0, sizeof (idle));
    idle.since = now;
    restore_irq(oldlevel);

    ramlog_printf("idle: stopped %lu times, %lu of %lu ms, longest %lu us",
                  (unsigned long)waits, (unsigned long)asleep,
                  (unsigned long)ms, (unsigned long)longest);
}
#endif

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

/* An abort that is pending ends every WFI at once, also when it is masked as it
 * always is here. None is expected: take it, and say so in the log. There is no
 * address, the CPU doesn't know it for an imprecise abort. */
void take_abort(const char *when)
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

/* In the first round each step is in the log at once: a sleep without an end
 * shows if the wait came back, and what came last after it */
static bool first_round;
#define STEP_LOG(text)  do { if (first_round) ramlog_puts(text); } while (0)

/* Once. Interrupts are off in the CPU, that doesn't stop them from waking. */
static bool sleep_once(enum imx37_sleep_level level, const struct lp_regs *found)
{
    struct lp_regs regs = lp_for_level(level, *found);

    box_text("slp:once");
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

    box_text("slp:regs");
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
    STEP_LOG(l2 ? "sleep: waits, L2 off" : "sleep: waits");
    take_probe(&before_wait);
    take_abort("before");
    box_text("slp:wait");
    int rc = sleep_wfi(l2 ? L2CC_BASE_ADDR : 0);
    box_text("slp:woke");
    BOX_TEST_HANG(6);
    take_probe(&after_wait);
    STEP_LOG("sleep: the wait ended");
    if (level >= SLEEP_WAIT)
        TZIC_DSMINT = 0;
    lp_write(found);
    box_text("slp:back");
    STEP_LOG("sleep: clocks as before");
    if (l2 && rc == 0 && !l2_enable())
        ramlog_puts("sleep: L2 cache doesn't come back");
    take_abort("after");
    box_text("slp:L2ok");
    STEP_LOG("sleep: L2 as before");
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

/* Everything but the two pins, see watch_pins() */
static void prepare(struct saved *s, bool clock)
{
    for (int i = 0; i < TZIC_NUM_INTS / 32; i++)
    {
        s->enabled[i] = TZIC_ENSET(i);
        TZIC_ENCLEAR(i) = 0xffffffff;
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

/* From here on a press of Power is remembered until pin_woke() looks, however
 * short. The status bit doesn't need the interrupt to be on. */
static void watch_pins(struct saved *s)
{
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
    }
}

/* Now they can wake as well, also with what is remembered of Power. The cable
 * only counts if it is in. */
static void arm_pins(void)
{
    PORT_REG(1, GPIO_ISR) = 1u << 26;
    for (int i = 0; i < NUM_PINS; i++)
    {
        PORT_REG(wake_pins[i].port, GPIO_IMR) = 1u << wake_pins[i].pin;
        enable_wake_int(INT_GPIO1_HIGH + (wake_pins[i].port - 1) * 2);
    }
}

static void put_back_pins(const struct saved *s)
{
    for (int i = 0; i < NUM_PINS; i++)
    {
        int port = wake_pins[i].port;
        PORT_REG(port, GPIO_IMR) = s->imr[i];
        PORT_REG(port, GPIO_ICR2) = s->icr[i];
        PORT_REG(port, GPIO_ISR) = 1u << wake_pins[i].pin;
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

    put_back_pins(s);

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

        first_round = info->rounds == 0;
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
        /* How long the wait was. The timer stands still in STOP, so there the
         * clock tells (as it is, before the checks below). That time holds the
         * 1 ms of udelay() above, the clock's periods and what the core needs
         * to come back (the emulator has 5 ms): a round of a real sleep is as
         * long as its alarm, at least a second, so there "at once" is below
         * 10 ms. */
        uint32_t wait_us = clock && level == SLEEP_STOP ?
                           (uint32_t)MIN(step * 1000000 >> 15, 0xffffffffu) :
                           round_us;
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
        box_asleep(info->seconds);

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
        if (!wake && wait_us < (level == SLEEP_STOP && clock ? 10000 : 1000))
        {
            if (quick++ == 0)
                quick_since = before_wait.gpt;
            if (quick >= 100 ||
                (level != SLEEP_STOP && after_wait.gpt - quick_since >= 2000000))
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
bool level_failed(enum imx37_wake wake)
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
#if (defined(YPR0N_IDLE_WFI_SAFE) || defined(YPR0N_BOX)) && !defined(BOOTLOADER)
    imx37_idle_log();
#endif
    box_text("slp:sound off");
#ifdef BOOTLOADER
    audio_ypr0n_mute(true);     /* the sound was never set up */
#else
    audio_ypr0n_close();
#endif
    box_text("slp:screen off");
    backlight_hw_off();         /* and the screen */
    box_text("slp:clocks");
    ccm_gate(CG_RTC, true);
    ccm_gate(CG_GPC_DVFS, true); /* as arch_idle (kernel 0xc0023b8c), the
                                  * suspend code doesn't */
    ascodec_lock();             /* no transfer may be under way */
    int oldlevel = disable_irq_save();

    /* Switching the screen off took time. The pins remember from here on, the
     * tick has counted until here. */
    watch_pins(&saved);
#if defined(PCM_YPR0N_SDMA) && !defined(BOOTLOADER)
    /* The CCM asks the SDMA for its consent before the clocks stop. It gets it
     * on the player from one in reset, nobody has seen it from one in use. */
    if (!pcm_ypr0n_dma_off() && level > SLEEP_DOZE)
    {
        ramlog_puts("sleep: the SDMA doesn't stop. Level 1 instead");
        level = SLEEP_DOZE;
    }
#endif
    wake = button_or_cable();
#ifndef BOOTLOADER
    if (wake >= 0 && button_power_tapped())
        wake = SLEEP_BUTTON_HELD;
#endif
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

        /* The alarm's test took 2 seconds, so look at the buttons again, and
         * for a tap that is over by now. One that comes after this still ends
         * the wait at once. */
        arm_pins();
        enum imx37_wake now = button_or_cable();
        if (now >= 0 && pin_woke(0))
        {
            ramlog_puts("sleep: Power was high for a moment, is down");
            now = SLEEP_BUTTON_HELD;
        }
        if (now < 0)
            wake = now;
        else
        {
            box_sleeps();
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
            box_slept();
        }
        box_text("slp:put back");
        put_back(&saved);
        box_text("slp:is back");
    }
    else
        put_back_pins(&saved);

    restore_irq(oldlevel);
    ascodec_unlock();
    log_registers("after");     /* reads the GPC, so before its clock goes */
    ccm_gate(CG_GPC_DVFS, false);
    ccm_gate(CG_RTC, false);
    ramlog_printf("sleep: end: %s, %u s", imx37_wake_name(wake), info->seconds);

    if (wake == WAKE_CHECK || wake == WAKE_TIME)
        return wake;
    box_text("slp:screen on");
    backlight_hw_on();
    box_text("slp:end");

    /* Not for ever: holding the button is also a way to reset */
    button_drop_press();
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
    case SLEEP_BUTTON_HELD:     return "a button is or was held";
    case SLEEP_PMU_ERROR:       return "power chip doesn't answer";
    case SLEEP_WATCHDOG:        return "watchdog not running";
    case SLEEP_RAM_SETUP:       return "memory setup is different";
    case SLEEP_NO_ALARM:        return "clock alarm doesn't work";
    case SLEEP_NOT_READY:       return "chip not ready to sleep";
    case SLEEP_CPU_CLOCK:       return "processor clock is different";
    default:                    return "no such level";
    }
}
