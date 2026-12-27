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
/* Black box, only with -DYPR0N_DEBUG: what the player did last, in RAM that a
 * reset leaves alone, for the next start to write to the card. A build with only
 * -DYPR0N_BOX_SAVER records nothing: it leaves that RAM alone, and at its start
 * writes what the debug build left there. */
#ifndef BLACKBOX_YPR0N_H
#define BLACKBOX_YPR0N_H

#include "config.h"

#if defined(YPR0N_DEBUG) && !defined(BOOTLOADER) && !defined(PLUGIN) && \
    !defined(CODEC)
#define YPR0N_BOX
#endif
#if defined(YPR0N_BOX) || (defined(YPR0N_BOX_SAVER) && !defined(BOOTLOADER) && \
    !defined(PLUGIN) && !defined(CODEC))
#define YPR0N_BOX_SAVES
#endif

#ifdef YPR0N_BOX_SAVES
#include <stdbool.h>
#include <stdint.h>

enum box_kind
{
    BOX_NONE,
    BOX_TEXT,       /* 8 letters */
    BOX_I2C,        /* see box_i2c() */
    BOX_SD,         /* see box_sd() */
    BOX_DATA,       /* see box_data() */
    BOX_SYSCTL,     /* b: about to be written to the card controller's SYSCTL */
    BOX_PMU,        /* a: register << 8 | sub-register, b: value */
    BOX_BUTTON,     /* a: buttons */
    BOX_CHARGER,    /* a: status, b: state */
    BOX_GATE,       /* a: gate | on << 8, b: from where */
    BOX_SWITCH,     /* a: thread | the one before << 8, b: where it goes on */
    BOX_IRQ,        /* a: number | how often the last << 8, b: interrupted */
    BOX_MORE,       /* a: thread switches and gates that were left out */
    BOX_MEMORY,     /* a: address, b: what is there now */
    BOX_MEMORY_WAS, /* a: enum box_damage, b: what was there */
    BOX_STUCK,      /* a: 1 main thread stuck, 0 goes on; b: ms */
    BOX_FAULT,      /* a: pc of a crash, b: lr */
    BOX_TIME,       /* a: tick. In each list every half hour, box_tick() */
    BOX_SLEPT,      /* a: ms asleep, b: see box_gap(), and BOX_ROUNDS */
    BOX_KINDS
};
enum box_damage { DAMAGE_CODE, DAMAGE_COPY, DAMAGE_GAP, DAMAGE_STACK };

/* How a session ended. OFF, RESTART and SAVED are fine, the rest gets saved. */
enum box_end
{
    BOX_RUNS, BOX_OFF, BOX_RESTART, BOX_SAVED, BOX_FORCED_OFF, BOX_CRASH,
    BOX_GAVE_UP, BOX_ENDS
};

/* boxswitch-ypr0n.c: for searching on the player with one build. Off is the
 * careful way for the first four and the CPU's speed. */
enum box_switch
{
    SW_CHARGE_350,      /* 350 mA with a cable. Off: stays 55 mA */
    SW_IDLE_WFI,        /* stops the CPU when idle, with its L1 caches off: see
                         * imx37_idle(). Off: runs on, as Linux */
    SW_USB_AUDIO,       /* off: always the drive */
    SW_DEEP_SLEEP,      /* level 3. Off: level 1 in its place */
    SW_MEMORY_CHECK,
    SW_FAST_EVENTS,     /* thread switches, interrupts and clock gates too */
    SW_SD_DETAIL,       /* the steps of a card command, and each data block */
    SW_CPU_SLOW,        /* 200 MHz at 0.85 V when idle. Off: 532 MHz, 1.05 V */
    SW_USB_CONSOLE,     /* a serial port for the PC, boxusb-ypr0n.c. Off: the card */
#ifdef YPR0N_BOX        /* the saver only knows those above */
    SW_IDLE_PLAIN,      /* the same with the L1 on. That hung on the player. */
#endif
    SW_COUNT
};

enum box_sd_step        /* what a command is about to do */
{
    SD_STEP_IDLE, SD_STEP_SETUP, SD_STEP_SEND, SD_STEP_ANSWER, SD_STEP_DATA,
    SD_STEP_BUSY, SD_STEP_UNKNOWN   /* without SW_SD_DETAIL */
};

/* boxfile-ypr0n.c: main thread, once the card may be written */
void box_save(void);

#endif /* YPR0N_BOX_SAVES */

#ifdef YPR0N_BOX
/* All of these can be used anywhere, also with interrupts off. When they return
 * the event is in the RAM itself: so call them before what may hang. */
uint32_t box_event(enum box_kind kind, uint32_t a, uint32_t b);
void box_text(const char *text);            /* at most 16 letters */
void box_end(enum box_end end);             /* the first one counts */

/* Operations: the event at the start, how it ended is added later. rc 0 = good,
 * < 0 an error. first: first byte that was read, or -1 */
uint32_t box_i2c(int addr, const uint8_t *out, int nout, int nin);
void box_i2c_end(uint32_t event, int rc, int first);
void box_sd(int command, int blocks, bool write, uint32_t argument);
void box_sd_step(enum box_sd_step step);
void box_sd_end(int rc);
/* About to touch the data port. Done: not between the last word and the next
 * look at the controller's state, that would hide a state that is too old. */
void box_data_now(uint32_t words, bool write, uint32_t irqstat, uint32_t prsstat);
#define box_data(w, d, i, p) /* without the switch no register is read */ \
    do { if (box_on(SW_SD_DETAIL)) box_data_now(w, d, i, p); } while (0)
void box_data_done(void);

/* Kernel */
void box_start(uint32_t reset_reason);      /* after gpt_start() */
void box_log_start(void);                   /* after ramlog_init() */
void box_tick(void);
void box_irq(int irq, bool begins);
struct thread_entry;
void box_switch(const struct thread_entry *to);
void box_idle(void);                        /* core_sleep() */
void box_progress(void);                    /* of the main thread */
void box_main_waits(void);                  /* for a button: may take long */
void box_main_is(unsigned int id);
/* Sleep, without a tick: it begins, after each wait, it is over */
void box_sleeps(void);
void box_asleep(uint32_t seconds);
void box_slept(void);
void box_clock(uint32_t seconds);           /* read from the power chip */

/* memcheck-ypr0n.c: has something changed memory that must stay the same? */
void memcheck_start(void);
void memcheck_step(void);

bool box_on(enum box_switch s);
void box_switches_start(void);              /* those of the last start */
void box_switches_read(void);               /* from the card */
/* Also in debug.txt. False: that can't be written, and nothing changed. */
bool box_switch_set(enum box_switch s, bool on);
/* Only one of these is ever on, the last one: a CPU that hangs at the low voltage
 * is also reset at it */
#define SW_RISKY    (1u << SW_IDLE_WFI | 1u << SW_IDLE_PLAIN | 1u << SW_CPU_SLOW)
/* Not from the USB console, and in the menu only with box_real_press() */
#define SW_BY_HAND  (SW_RISKY | 1u << SW_USB_CONSOLE)
static inline bool box_stops_cpu(void)
{
    return box_on(SW_IDLE_WFI) || box_on(SW_IDLE_PLAIN);
}
/* It was on in a session that hung, so it was switched off. Tells it once, and
 * changes debug.txt. For the start screen. */
bool box_idle_dropped(void);
/* boxbank-ypr0n.c: that session, before box_start() used its place */
bool box_idle_hung(void);
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
bool cpu_is_fast(void);                     /* cpufreq-imx37.c */
#else
#define cpu_is_fast()   true                /* it never changes */
#endif

/* button-ypr0n.c. Select on the player itself, not from the PC: let go first,
 * then pressed, within so many ticks. */
bool box_real_press(int ticks);
unsigned int box_presses(void);             /* since the start, repeats not */
const char *box_switch_name(int s);

/* boxfile-ypr0n.c: the name of the newest file. False: there is none. */
bool box_newest(char *name, int size);

/* boxusb-ypr0n.c */
void box_usb_start(void);
int box_usb_buttons(void);                  /* that the PC presses */
void box_usb_open(bool open);
void box_usb_received(const unsigned char *data, int length);

/* Test builds hang on purpose, -DBOX_TEST=n: see box_test() */
#ifdef BOX_TEST
void box_test(void);
extern volatile bool box_test_now;
#define BOX_TEST_HANG(n)  do { while (BOX_TEST == (n) && box_test_now); } while (0)
#else
#define BOX_TEST_HANG(n)  do { } while (0)
#endif

#else /* nothing is left of it */
#define box_event(k, a, b)                  do { } while (0)
#define box_text(t)                         do { } while (0)
#define box_end(e)                          do { } while (0)
#define box_sd(c, n, w, a)                  do { } while (0)
#define box_sd_step(s)                      do { } while (0)
#define box_sd_end(rc)                      do { } while (0)
#define box_data(w, d, i, p)                do { } while (0)
#define box_data_done()                     do { } while (0)
#define box_sleeps()                        do { } while (0)
#define box_asleep(s)                       do { } while (0)
#define box_slept()                         do { } while (0)
#define BOX_TEST_HANG(n)                    do { } while (0)
#endif

#endif /* BLACKBOX_YPR0N_H */
