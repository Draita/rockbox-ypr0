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
#include <stdarg.h>
/* What the owner can see of a crash afterwards. The RAM log outlives a restart
 * and has all of it; here the next start of Rockbox looks at how the last one
 * ended, and saves the end of that log on the card. */

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "thread.h"
#include "file.h"
#include "lcd.h"
#include "rbpaths.h"
#include "timefuncs.h"
#include "rbversion.h"
#include "guarded_writes.h"
#include "mmu-imx37.h"
#include "ramlog.h"
#include "crash-ypr0n.h"
#include "marker-ypr0n.h"
#include "sleep-imx37.h"
#include "sd-target.h"
#include "power.h"
#include "powermgmt.h"
#include "../../../../kernel/thread-internal.h"

#define CRASH_FILE      ROCKBOX_DIR "/crash.txt"
#define FILE_MAX        (32*1024)   /* then it starts again */
#define NOTE_MAX        1800

/* Lines of the log that mean something here */
static const char started[] = "\nRockbox starts, ";
static const char next_start[] = "\nnative start";
static const char saving[] = "crash: saving";
static const char saved[] = "crash: saved";

static const char forced[] = "forced off";
static const char log_waits[] = "log: waits";
static const char log_saving[] = "log: saving";
static const char log_saved[] = "log: saved";
static const char log_failed[] = "log: not saved";

#define LOG_FILE        ROCKBOX_DIR "/last-log.txt"
static bool keep_log;           /* the last session's is worth saving */

static char note[NOTE_MAX + 1];
static const char *reason;      /* NULL: nothing to tell */

/** While it crashes **/

/* Is it the address after a call? Only what is mapped can be looked at. */
static bool is_return(uint32_t a)
{
    extern char _textend[], codecbuf[];

    if ((a & 3) || a < IMAGE_BASE + 4 ||
        (a >= (uint32_t)_textend && a < (uint32_t)codecbuf + 4) ||
        a >= UNCACHED_TOP)
        return false;

    uint32_t call = *(uint32_t *)(a - 4);
    return (call & 0x0f000000) == 0x0b000000 ||     /* bl */
           (call & 0x0ffffff0) == 0x012fff30 ||     /* blx */
           (call & 0x0e50f000) == 0x0410f000 ||     /* ldr pc after mov lr */
           (call & 0x0ffffff0) == 0x01a0f000;       /* mov pc after mov lr */
}

#ifdef YPR0N_DEBUG
int crash_returns(uint32_t sp, uint32_t *to, int max)
{
    extern char stack_guard[], irq_guard[], exc_guard[];
    const uint32_t guards[] = { (uint32_t)stack_guard, (uint32_t)irq_guard,
                                (uint32_t)exc_guard };
    int n = 0;

    if ((sp & 3) || sp < IMAGE_BASE || sp >= UNCACHED_TOP)
        return 0;
    for (int i = 0; i < 128 && n < max && sp < UNCACHED_TOP; i++, sp += 4)
    {
        for (unsigned int g = 0; g < ARRAYLEN(guards); g++)
            if (sp - guards[g] < 0x1000)
                return n;           /* not mapped */
        uint32_t a = *(uint32_t *)sp;
        if (a == 0xdeadbeef)
            break;                  /* another stack */
        if (is_return(a))
            to[n++] = a;
    }
    return n;
}
#endif

/* Where it is called from: whatever looks like it on the stack */
void crash_trace(uint32_t sp)
{
    extern char stack_guard[], irq_guard[], exc_guard[];
    const char * const guards[] = { stack_guard, irq_guard, exc_guard };
    char line[100];
    int len = 0;

    sp = ALIGN_UP(sp, 4);
    for (unsigned int i = 0; i < ARRAYLEN(guards); i++)
        if (sp - (uint32_t)guards[i] < 0x1000)
            sp = (uint32_t)guards[i] + 0x1000;  /* the stack was too small */
    if (sp < IMAGE_BASE || sp >= UNCACHED_TOP)
        return;

    line[0] = 0;
    for (int i = 0; i < 256 && len < 90 && sp < UNCACHED_TOP; i++, sp += 4)
    {
        uint32_t a = *(uint32_t *)sp;
        if (a == 0xdeadbeef || sp + 4 == (uint32_t)irq_guard ||
            sp + 4 == (uint32_t)exc_guard)
            break; /* another stack, or a page that is not mapped */
        if (is_return(a))
            len += snprintf(line + len, sizeof (line) - len, " %lx",
                            (unsigned long)a);
    }
    ramlog_printf("called from:%s", line);
}

void crash_thread(uint32_t psr)
{
    const struct thread_entry *now = __running_self_entry();
    ramlog_printf("in thread %s%s", now && now->name ? now->name : "?",
                  (psr & 0x1f) == 0x12 ? ", in an interrupt" : "");
}

/* From the tick, when the watchdog or battery_tick() is about to end it: what
 * runs now, and what the main thread waits for */
void crash_hang(unsigned int main_thread)
{
    extern char irq_guard[]; /* its page, then the interrupts' stack */
    struct thread_entry *now = __running_self_entry();
    struct thread_entry *main = __thread_id_entry(main_thread);

    /* irq_handler() saves the address first, and interrupts don't nest */
    ramlog_printf("hang: now at %lx in thread %s. The main thread is",
                  (unsigned long)*(uint32_t *)(irq_guard + 0x3000 - 4), now->name ? now->name : "?");
    if (now != main)
        crash_trace(main->context.sp);
    else
    {
        uint32_t sp;
        asm volatile ("mrs r1, cpsr   \n"
                      "cps #0x1f      \n"
                      "mov %0, sp     \n"
                      "msr cpsr_c, r1 \n" : "=r"(sp) : : "r1");
        crash_trace(sp);
    }
}

/** At the next start **/

static int find(const char *text, int from, int end, const char *what)
{
    const int n = strlen(what);

    for (int i = from; i + n <= end; i++)
    {
        int k = 0;
        while (k < n && text[i + k] == what[k])
            k++;
        if (k == n)
            return i;
    }
    return -1;
}

/* Before anything new goes in the log, which may push out the old. That runs
 * on the few kB of the last start, uncached: some milliseconds. */
#ifdef YPR0N_IDLE_WFI_SAFE
static bool reset_in_pause, pauses_on, pauses_to_save;

/* Whatever the reset was. After a freeze it is mostly Power held for long and
 * a normal start, which the reset reason can't tell from any other. */
static void look_at_pauses(void)
{
    volatile uint32_t *mark = (uint32_t *)UNCACHED_ADDR(PAUSE_ADDR);

    reset_in_pause = *mark == PAUSE_MAGIC;
    *mark = 0;
}
#endif

#ifdef HAVE_NAND_PRESENT
static bool reset_while_open, internal_off, internal_save;
#endif

void crash_look(bool watchdog)
{
#ifdef HAVE_NAND_PRESENT
    volatile uint32_t *mark = (uint32_t *)UNCACHED_ADDR(INTERNAL_ADDR);
    reset_while_open = *mark == INTERNAL_MAGIC;
    *mark = 0;
#endif
#ifdef YPR0N_IDLE_WFI_SAFE
    look_at_pauses();
#endif
    static const struct { const char *text, *reason; } signs[] =
    {
        { "*PANIC*", "panic" },
        { "*** ", "crash" },
        { "start: gives up", "the start hung" },
        { "battery: no measurement", "it hung, or the battery could not be measured" },
    };
    const struct ramlog_head *head = ramlog_find();

    if (!head)
        return;

    const char *text = (const char *)(head + 1);
    int len = head->length, from = -1, at = -1, end;

    /* The last time Rockbox was started, up to what came after it */
    for (int i = 0; (i = find(text, i, len, started)) >= 0; i++)
        from = i + 1;
    /* A long log loses its start. What crashed is still in it. */
    const bool complete = from >= 0;
    if (!complete)
        from = 0;
    end = find(text, from, len, next_start);
    if (end < 0)
        end = len;

    /* All of the log is kept unless Rockbox ended because somebody wanted it
     * to: after a crash, the watchdog, Power held for long, the reset pin. Also
     * if the last one could not save it. Not if saving is what went wrong. */
    if ((complete || len > RAMLOG_TEXT_SIZE / 2) &&
        (find(text, from, end, log_saving) < 0 ||
         find(text, from, end, log_saved) >= 0 ||
         find(text, from, end, log_failed) >= 0))
        keep_log = find(text, from, end, log_waits) >= 0 ||
                   find(text, from, end, log_failed) >= 0 ||
                   find(text, from, end, forced) >= 0 ||
                   find(text, from, end, "start: gives up") >= 0 ||
                   (find(text, from, end, "\npower off") < 0 &&
                    find(text, from, end, "\nrestart") < 0);

    for (unsigned int i = 0; i < ARRAYLEN(signs) && at < 0; i++)
    {
        at = find(text, from, end, signs[i].text);
        if (at >= 0)
            reason = signs[i].reason;
    }
    if (at < 0)
    {
        if (!watchdog || !complete ||
            find(text, from, end, "\npower off") >= 0 ||
            find(text, from, end, "\nrestart") >= 0)
            return;
        reason = "it hung, the watchdog restarted it";
        at = end;
    }

    /* If this is what crashed the last time, don't do it for ever */
    if (find(text, from, end, saving) >= 0 && find(text, from, end, saved) < 0)
    {
        reason = NULL;
        return;
    }

    /* The first line has the version. Then what was before the crash, and
     * after it. Byte by byte: this memory takes nothing else for sure. */
    int n = 0, i = from;
    if (complete)
        while (i < end && n < 200 && (note[n++] = text[i++]) != '\n');
    if (end - i > NOTE_MAX - n)
        i = MAX(i, MIN(at - 700, end - (NOTE_MAX - n)));
    while (i < end && n < NOTE_MAX)
        note[n++] = text[i++];
}

void crash_log_start(void)
{
    ramlog_puts("Rockbox starts, " RBVERSION);
}

#ifdef HAVE_GUARDED_WRITES
static bool save(void)
{
    if (!sdguard_on())
        return false;

    int fd = open(CRASH_FILE, O_WRONLY|O_CREAT|O_APPEND, 0666);
    if (fd >= 0 && lseek(fd, 0, SEEK_END) > FILE_MAX)
    {
        close(fd);
        fd = open(CRASH_FILE, O_WRONLY|O_CREAT|O_TRUNC, 0666);
    }
    if (fd < 0)
        return false;

    int len = strlen(note);
    struct tm *tm = get_time();
    fdprintf(fd, "\n=== %s. Seen at the next start, %04d-%02d-%02d %02d:%02d\n",
             reason, tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
             tm->tm_hour, tm->tm_min);
    bool good = write(fd, note, len) == len;
    return close(fd) == 0 && good;
}
#endif

/* All of the RAM log, in place of the one before */
static void save_log(void)
{
    static char copy[RAMLOG_TEXT_SIZE];
    bool good = false;
    int fd = -1;

#ifdef HAVE_GUARDED_WRITES
    if (sdguard_on())
    {
        ramlog_puts(log_saving);
        /* it may move while the card is busy */
        int oldlevel = disable_irq_save();
        const struct ramlog_head *head = ramlog_find();
        int len = head ? (int)head->length : 0;
        if (head)
            memcpy(copy, head + 1, len);
        restore_irq(oldlevel);

        fd = open(LOG_FILE, O_WRONLY|O_CREAT|O_TRUNC, 0666);
        if (fd >= 0)
        {
            good = write(fd, copy, len) == len;
            good = close(fd) == 0 && good;
        }
        ramlog_puts(good ? log_saved : log_failed);
    }
#endif
    if (fd < 0)
        ramlog_puts(log_waits);
}

#ifdef YPR0N_IDLE_WFI_SAFE
/* On the card from the first pauses to a normal end, for if the memory was
 * without power in between */
#define PAUSES_FILE     ROCKBOX_DIR "/cpu-pauses.on"

void cpu_pauses_file(void)
{
#ifdef HAVE_GUARDED_WRITES
    if (!sdguard_on_nowait())
        return;
#endif
    if (file_exists(PAUSES_FILE) == pauses_on)
        return;
    if (!pauses_on)
    {
        remove(PAUSES_FILE);
        return;
    }
    int fd = open(PAUSES_FILE, O_WRONLY|O_CREAT|O_TRUNC, 0666);
    if (fd >= 0)
        close(fd);
}

int cpu_pauses_start(int setting)
{
    static bool done;

    if (done)
        return setting;
    done = true;
    if (setting == CPU_PAUSES_NOT_NOW)
        setting = CPU_PAUSES_ON;
    if (setting != CPU_PAUSES_ON)
        return setting;
    if (reset_in_pause)
    {
        ramlog_puts("idle: the player was reset in a pause of the CPU. The "
                    "setting is off now");
        pauses_to_save = true;
        return CPU_PAUSES_OFF;
    }
    if (file_exists(PAUSES_FILE))
    {
        ramlog_puts("idle: no normal end the last time, so no pauses until "
                    "the next start");
        return CPU_PAUSES_NOT_NOW;
    }
    return setting;
}

void cpu_pauses_set(int setting)
{
    bool on = setting == CPU_PAUSES_ON;

    imx37_idle_allow(on);
    if (on != pauses_on)
    {
        pauses_on = on;
        cpu_pauses_file();
    }
}

bool cpu_pauses_to_save(void)
{
    bool save = pauses_to_save;
    pauses_to_save = false;
    return save;
}
#endif

#ifdef HAVE_NAND_PRESENT
#define INTERNAL_FILE   ROCKBOX_DIR "/internal.open"

static bool internal_open, low_battery, sleeps;

static void internal_file(void)
{
#ifdef HAVE_GUARDED_WRITES
    if (!sdguard_on_nowait())
        return;
#endif
    bool wanted = internal_open && !low_battery && !sleeps;
    if (file_exists(INTERNAL_FILE) == wanted)
        return;
    if (!wanted)
    {
        remove(INTERNAL_FILE);
        return;
    }
    int fd = open(INTERNAL_FILE, O_WRONLY|O_CREAT|O_TRUNC, 0666);
    if (fd >= 0)
        close(fd);
}

void internal_mark(bool on)
{
    *(volatile uint32_t *)UNCACHED_ADDR(INTERNAL_ADDR) = on ? INTERNAL_MAGIC : 0;
    internal_open = on;
    internal_file();
}

void internal_low_battery(bool low)
{
    low_battery = low;
    internal_file();
}

void internal_asleep(bool asleep)
{
    sleeps = asleep;
    internal_file();
}

void internal_forget(void)
{
    *(volatile uint32_t *)UNCACHED_ADDR(INTERNAL_ADDR) = 0;
}

bool internal_start(bool setting)
{
    static bool done;

    if (done)
        return setting;
    done = true;
    if (!reset_while_open && !file_exists(INTERNAL_FILE))
        return setting;
    ramlog_printf("flash: the last start ended with it open (%s). The setting "
                  "is off now", reset_while_open ? "memory" : "file");
    internal_off = setting;
    internal_save = true;
    return false;
}

bool internal_turned_off(void)
{
    return internal_off;
}

bool internal_to_save(void)
{
    bool save = internal_save;
    internal_save = false;
    return save;
}
#endif

#define LINES_FILE      ROCKBOX_DIR "/native-log.txt"
#define LINES_OLD       ROCKBOX_DIR "/native-log-old.txt"
#define LINES_MAX       0x100000

#ifndef YPR0N_BUILD
#define YPR0N_BUILD     0
#endif

/* What is new in the RAM log goes behind the same file that LightROM keeps, so
 * that it can be read without starting that. By a thread, with a good battery;
 * what goes wrong is left. */
void native_log_save(void)
{
#ifdef HAVE_GUARDED_WRITES
    static char copy[RAMLOG_TEXT_SIZE];
    static uint32_t saved;

    if (!battery_level_safe() || !sdguard_on() || ramlog_total == saved)
        return;

    int oldlevel = disable_irq_save();
#ifdef YPR0N_DEBUG
    ramlog_tail("", 0, 0, 1);   /* that isn't in ramlog_total */
#endif
    const struct ramlog_head *head = ramlog_find();
    int len = head ? (int)MIN(head->length, ramlog_total - saved) : 0;
    if (len > 0)
        memcpy(copy, (const char *)(head + 1) + head->length - len, len);
    uint32_t total = ramlog_total;
    restore_irq(oldlevel);
    if (len <= 0)
        return;

    int fd = open(LINES_FILE, O_WRONLY|O_CREAT|O_APPEND, 0666);
    if (fd >= 0 && lseek(fd, 0, SEEK_END) > LINES_MAX)
    {
        close(fd);
        remove(LINES_OLD);
        if (rename(LINES_FILE, LINES_OLD) < 0)
            return;
        fd = open(LINES_FILE, O_WRONLY|O_CREAT|O_APPEND, 0666);
    }
    if (fd < 0)
        return;

    struct tm *tm = get_time();
    fdprintf(fd, "\n=== %s native %s, build %d, %04d-%02d-%02d %02d:%02d, "
             "%d mV\n", saved ? "the same start," : "a start of",
             RBVERSION, YPR0N_BUILD, tm->tm_year + 1900, tm->tm_mon + 1,
             tm->tm_mday, tm->tm_hour, tm->tm_min, _battery_voltage());
    bool good = write(fd, copy, len) == len;
    if (close(fd) == 0 && good)
        saved = total;
#endif
}

void crash_switch_off(void)
{
#ifdef HAVE_NAND_PRESENT
    internal_mark(false);
#endif
#ifdef YPR0N_IDLE_WFI_SAFE
    pauses_on = false;
    cpu_pauses_file();
#endif
    native_log_save();
    if (sd_ypr0n_errors())
        save_log();
}

#ifdef YPR0N_BACKGROUND_CHECK
/* The check is over: now the log can be written, if writing is on */
void crash_log_checked(void)
{
    if (keep_log)
    {
        keep_log = false;
        save_log();
    }
}
#endif

void crash_report(void)
{
#ifndef YPR0N_BACKGROUND_CHECK
    if (keep_log)       /* with the background check: crash_log_checked() */
        save_log();
#endif
    if (!reason)
        return;

#ifdef HAVE_GUARDED_WRITES
    ramlog_puts(saving);
    bool good = save();
    ramlog_puts(good ? saved : "crash: saved nothing");
    if (good)
        return;
#endif
    lcd_clear_display();
    lcd_puts(0, 1, "Rockbox stopped the last time:");
    lcd_puts(0, 2, reason);
    lcd_update();
    sleep(HZ*2);
}
