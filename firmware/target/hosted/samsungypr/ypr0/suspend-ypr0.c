/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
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

/* Suspend to RAM with the kernel of the player, instead of switching off.
 *
 * What the kernel (2.6.24) does and doesn't do, from its disassembly:
 * - It refuses with EPERM while the power key or external power is active.
 * - It can report success without having slept, so the time is compared.
 * - It removes the memory card, and finds it again after waking up.
 * - The drivers for sound and radio do nothing. That is up to us.
 * - A tap on the power key wakes it up. A long press is a separate interrupt
 *   that powers the player off, hence no sleep before the key is released.
 *
 * utils/ypr0tools/sleeptest does the same steps with more checks. If the
 * player turns out to need the clock of the power gating controller for waking
 * up, a kernel module that keeps it on has to be loaded by the script that
 * starts Rockbox. Nothing here depends on it. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* O_NOATIME */
#endif
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "suspend.h"
#include "audiohw.h"
#include "backlight.h"
#include "backlight-target.h"
#include "button.h"
#include "gpio-ypr.h"
#include "pcm-alsa.h"
#include "pcm_mixer.h"
#include "power.h"
#include "powermgmt.h"
#include "rtc.h"

#define STATE_FILE      "/sys/power/state"
#define USB_DEVICE      "/dev/minivet"
#define USB_POWER_PIN   0x4d03 /* the pin that the kernel checks as well */
#define MESSAGE_LIGHT   (60*HZ)
#define MIN_SLEEP       1500 /* ms, anything below was no sleep */

static long long clock_ms(clockid_t id)
{
    struct timespec t;

    clock_gettime(id, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* ---- internal storage ----
 *
 * The flash driver looks at the result of the last write to a bank only when
 * it uses that bank again, and has no code for sleep. A wrong status after
 * waking up would make it mark a good block as bad. So: nothing is written
 * after the last sync, reads in many places finish what is open, and nothing
 * may be written after waking until the same data was read again. */

#define PROBE_PIECE     16384
#define PROBE_PIECES    8 /* of each big file, spread evenly */
#define MAX_STORAGES    4

/* The small ones are what was written last, the big ones are there to reach
 * many places. Of our own binary a part always comes from memory, as it is in
 * use. The last one is on the other file system. */
static const char * const probe_files[] = {
    "/mnt/media0/.rockbox/.resume.cfg.new",
    "/mnt/media0/.rockbox/config.cfg.new",
    "/mnt/media0/.rockbox/config.cfg",
    "/mnt/media0/.rockbox/.playlist_control",
    "/mnt/media0/.rockbox/rockbox",
    "/mnt/media0/.rockbox/rockbox.1",
    "/mnt/media0/.rockbox/database_4.tcd",
    "/mnt/media0/.rockbox/database_idx.tcd",
    "/mnt/media0/.rockbox/codepages/932.cp",
    "/usr/local/bin/bc",
};
static int probe_fd[ARRAYLEN(probe_files)];
static unsigned long probe_sum;
static int probe_bytes, probe_time, check_time, locked_kb;
static volatile enum storage_state probe_state;
static bool probe_running;

static struct storage
{
    char dev[64], dir[64];
    unsigned long flags;
    bool readonly;
} storages[MAX_STORAGES];
static int storage_count;

static bool has_option(const char *options, const char *name)
{
    size_t len = strlen(name);

    for (; options; options = strchr(options, ','), options += !!options)
        if (!strncmp(options, name, len) &&
            (options[len] == ',' || options[len] == '\0'))
            return true;
    return false;
}

/* The writable file systems on the internal storage */
static void find_storages(void)
{
    static const struct { const char *name; unsigned long flag; } known[] = {
        { "nosuid", MS_NOSUID }, { "nodev", MS_NODEV },
        { "noexec", MS_NOEXEC }, { "sync", MS_SYNCHRONOUS },
        { "noatime", MS_NOATIME }, { "nodiratime", MS_NODIRATIME },
    };
    char line[512], type[32], options[256];
    FILE *f = fopen("/proc/mounts", "r");

    storage_count = 0;
    if (!f)
        return;
    while (storage_count < MAX_STORAGES && fgets(line, sizeof(line), f))
    {
        struct storage *s = &storages[storage_count];
        bool new = true;

        if (sscanf(line, "%63s %63s %31s %255s", s->dev, s->dir, type,
                   options) != 4 || strncmp(s->dev, "/dev/stl", 8) ||
            strcmp(type, "vfat") || has_option(options, "ro"))
            continue;
        for (int i = 0; i < storage_count; i++)
            if (!strcmp(storages[i].dev, s->dev))
                new = false; /* bind mount */
        if (!new)
            continue;
        s->readonly = false;
        s->flags = 0;
        for (unsigned i = 0; i < ARRAYLEN(known); i++)
            if (has_option(options, known[i].name))
                s->flags |= known[i].flag;
        storage_count++;
    }
    fclose(f);
}

static bool set_readonly(bool readonly)
{
    bool ok = true;

    for (int i = 0; i < storage_count; i++)
    {
        struct storage *s = &storages[i];

        if (s->readonly == readonly)
            continue;
        if (mount(s->dev, s->dir, "vfat", MS_REMOUNT | s->flags |
                  (readonly ? MS_RDONLY : 0), NULL))
            ok = false;
        else
            s->readonly = readonly;
    }
    return ok;
}

/* stdout and stderr are the log of the start script on the internal storage.
 * A file that is open for writing prevents read-only. */
static char log_name[2][128];

static void log_close(void)
{
    int null = open("/dev/null", O_WRONLY);

    fflush(NULL);
    for (int i = 0; i < 2; i++)
    {
        char link[32];
        int len;

        snprintf(link, sizeof(link), "/proc/self/fd/%d", i + 1);
        len = readlink(link, log_name[i], sizeof(log_name[i]) - 1);
        log_name[i][MAX(len, 0)] = '\0';
        if (null < 0 || strncmp(log_name[i], "/mnt/", 5))
            log_name[i][0] = '\0'; /* no file, stays open */
        else
            dup2(null, i + 1);
    }
    if (null >= 0)
        close(null);
}

static void log_reopen(void)
{
    for (int i = 0; i < 2; i++)
    {
        int fd = log_name[i][0] ? open(log_name[i], O_WRONLY | O_APPEND) : -1;

        if (fd >= 0)
        {
            dup2(fd, i + 1);
            close(fd);
        }
    }
}

static void drop_caches(void)
{
    int fd = open("/proc/sys/vm/drop_caches", O_WRONLY);

    if (fd >= 0)
    {
        if (write(fd, "3\n", 2) < 0)
            errno = 0; /* the check still reads, only from memory */
        close(fd);
    }
}

/* Without this a message about storage that doesn't answer would wait for that
 * same storage: code and constants are read from their files when needed. All
 * other memory can't go anywhere, there is no swap. */
static int keep_in_memory(void)
{
    char line[256];
    int kb = 0;
    FILE *f = fopen("/proc/self/maps", "r");

    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f))
    {
        unsigned long start, end, inode;
        char prot[8];

        if (sscanf(line, "%lx-%lx %7s %*s %*s %lu", &start, &end, prot,
                   &inode) == 4 && inode && prot[0] == 'r' &&
            !mlock((void *)start, end - start))
            kb += (end - start) / 1024;
    }
    fclose(f);
    return kb;
}

/* Reads everything in probe_fd. Returns false if something can't be read. */
static bool probe_read(unsigned long *sum)
{
    static unsigned long buf[PROBE_PIECE / sizeof(unsigned long)];
    unsigned long a = 1, b = 0;

    probe_bytes = 0;
    for (unsigned i = 0; i < ARRAYLEN(probe_fd); i++)
    {
        off_t size, step = PROBE_PIECE;

        if (probe_fd[i] < 0)
            continue;
        size = lseek(probe_fd[i], 0, SEEK_END);
        if (size > PROBE_PIECE * PROBE_PIECES)
            step = (size / PROBE_PIECES) & ~4095;

        for (off_t pos = 0; pos < size; pos += step)
        {
            int len = pread(probe_fd[i], buf, MIN(PROBE_PIECE, size - pos),
                            pos);
            if (len != MIN(PROBE_PIECE, size - pos))
                return false;
            memset((char *)buf + len, 0, -len & 3);
            for (int k = 0; k < (len + 3) / 4; k++)
            {
                a += buf[k];
                b = (b << 1 | b >> 31) ^ a;
            }
            probe_bytes += len;
        }
    }
    *sum = b;
    return probe_bytes > 0;
}

/* After the last write. Returns false if the storage doesn't have what was
 * written, or can't be read. */
static bool storage_prepare(void)
{
    long long start = clock_ms(CLOCK_MONOTONIC);
    unsigned long written;
    bool ok;

    locked_kb = keep_in_memory();
    log_close();
    sync();
    find_storages();
    /* If this is refused nothing writes either, as no other thread runs, and
     * reading doesn't change the access time */
    set_readonly(true);

    for (unsigned i = 0; i < ARRAYLEN(probe_fd); i++)
        probe_fd[i] = open(probe_files[i], O_RDONLY | O_NOATIME);

    /* first what is in memory, then what is in the flash */
    ok = probe_read(&written);
    drop_caches();
    ok = probe_read(&probe_sum) && ok && probe_sum == written;
    probe_time = clock_ms(CLOCK_MONOTONIC) - start;
    return ok;
}

/* For everything that ends before the sleep */
static void storage_untouched(void)
{
    probe_running = true;
    probe_state = STORAGE_OK;
}

/* This can get stuck in the kernel, so it runs outside the main thread */
static void * probe_thread(void *arg)
{
    long long start = clock_ms(CLOCK_MONOTONIC);
    unsigned long sum;
    (void)arg;

    drop_caches();
    check_time = 0;
    bool ok = probe_read(&sum) && sum == probe_sum;
    check_time = clock_ms(CLOCK_MONOTONIC) - start;
    probe_state = ok ? STORAGE_OK : STORAGE_BAD;
    return NULL;
}

/* The message about the storage can stay for as long as the battery lasts */
static void message_light(bool start)
{
    static long off;

    if (start || button_status() != BUTTON_NONE)
        off = current_tick + MESSAGE_LIGHT;
    if (TIME_BEFORE(current_tick, off))
        backlight_hw_on();
    else
        backlight_hw_off();
}

enum storage_state suspend_storage_state(int timeout)
{
    long long end = clock_ms(CLOCK_MONOTONIC) + timeout;

    if (!probe_running)
    {
        pthread_t thread;
        pthread_attr_t attr;
        sigset_t all, old;

        message_light(true);

        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&attr, 64*1024);
        /* signals are for the main thread, see tick_start() */
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, &old);
        probe_running = !pthread_create(&thread, &attr, probe_thread, NULL);
        pthread_sigmask(SIG_SETMASK, &old, NULL);
        pthread_attr_destroy(&attr);
        if (!probe_running)
        {
            probe_running = true;
            probe_thread(NULL);
        }
    }
    /* usleep: other threads could want something from the storage */
    while (probe_state == STORAGE_WAIT && clock_ms(CLOCK_MONOTONIC) < end)
    {
        message_light(false);
        usleep(2000);
    }

    return probe_state;
}

/* Everything may write again */
static bool storage_restore(void)
{
    for (unsigned i = 0; i < ARRAYLEN(probe_fd); i++)
    {
        if (probe_fd[i] >= 0)
            close(probe_fd[i]);
        probe_fd[i] = -1;
    }
    munlockall();
    if (!set_readonly(false))
        return false; /* no second try, and the log stays closed */
    log_reopen();
    return true;
}

/* No sync, no exit handlers and no start script: nothing gets written. What
 * the kernel does is the same as at the end of any other power off. */
void suspend_power_off(void)
{
    reboot(RB_POWER_OFF);
    while (1)
        usleep(1000000);
}

/* ---- sleep ---- */

static char report[200]; /* written when the storage is known to work */

/* Clock chip, it runs on whatever the kernel does */
static time_t chip_seconds(void)
{
    struct tm tm;

    rtc_read_datetime(&tm);
    tm.tm_isdst = 0;
    return mktime(&tm);
}

static bool external_power(int usb_fd)
{
    /* not 0 or an error: better not sleep */
    return ioctl(usb_fd, USB_POWER_PIN, 0) != 0 ||
           (power_input_status() & POWER_INPUT);
}

enum suspend_result suspend_check(const char *mode)
{
    char modes[64] = "";
    int fd = open(STATE_FILE, O_RDWR), len = -1;
    bool power;

    if (fd >= 0)
    {
        len = read(fd, modes, sizeof(modes) - 1);
        close(fd);
    }
    if (len <= 0 || !strstr(modes, mode))
        return SUSPEND_FAILED;

    fd = open(USB_DEVICE, O_RDWR);
    power = external_power(fd);
    if (fd >= 0)
        close(fd);
    return power ? SUSPEND_EXT_POWER : SUSPEND_OK;
}

/* All buttons up for half a second, with the screen off */
static bool wait_released(void)
{
    long end = current_tick + 15*HZ;

    for (int up = 0; up < 10; )
    {
        /* the backlight thread can still have something in its queue */
        backlight_hw_off();
        sleep(HZ/20);
        if (button_status() != BUTTON_NONE || gpio_get(GPIO_POWER_KEY))
            up = 0;
        else
            up++;
        /* the battery or the sleep timer can ask for a real power off */
        if (TIME_AFTER(current_tick, end) || !sys_suspend_pending())
            return false;
    }
    return true;
}

enum suspend_result system_suspend(const char *mode)
{
    enum suspend_result result = SUSPEND_FAILED;
    long long mono, real;
    time_t chip;
    int state_fd, usb_fd, len, err;

    report[0] = 0;
    storage_count = 0;
    log_name[0][0] = log_name[1][0] = 0;
    for (unsigned i = 0; i < ARRAYLEN(probe_fd); i++)
        probe_fd[i] = -1;
    storage_untouched();

    /* sound: nothing plays any more, switch off the amplifier before the
     * clocks of the device stop */
    mixer_reset();
    audiohw_close();
    pcm_alsa_suspend();

    if (!sd_suspend())
    {
        backlight_hw_on();
        return SUSPEND_CARD_BUSY;
    }

    state_fd = open(STATE_FILE, O_WRONLY);
    usb_fd = open(USB_DEVICE, O_RDWR);

    backlight_on_ignore(true, 0);
    bool released = wait_released();

    /* No other thread runs from here on */
    backlight_hw_off();
    if (state_fd < 0 || !released)
        result = SUSPEND_FAILED;
    else if (!storage_prepare())
    {
        /* same as wrong data after waking up: write nothing any more */
        probe_state = STORAGE_BAD;
        result = SUSPEND_FAILED;
    }
    else
    {
        if (external_power(usb_fd))
            result = SUSPEND_EXT_POWER;
        else if (!gpio_get(GPIO_POWER_KEY))
        {
            probe_running = false;
            probe_state = STORAGE_WAIT;
            chip = chip_seconds();
            real = clock_ms(CLOCK_REALTIME);
            mono = clock_ms(CLOCK_MONOTONIC);

            len = write(state_fd, mode, strlen(mode));
            err = len < 0 ? errno : 0;

            /* the monotonic clock stands still during the sleep */
            mono = clock_ms(CLOCK_MONOTONIC) - mono;
            real = clock_ms(CLOCK_REALTIME) - real - mono;
            chip = chip_seconds() - chip;
            snprintf(report, sizeof(report), "SLEEP: %s, wrote %d, error %d, "
                     "slept %ld s, %ld s by clock chip, %d kB locked, "
                     "%d bytes checked in %d ms", mode, len, err, (long)(real / 1000), (long)chip,
                     locked_kb, probe_bytes, probe_time);
            if (len > 0 && (real >= MIN_SLEEP ||
                            chip * 1000LL - mono >= MIN_SLEEP))
                result = SUSPEND_OK;
        }
    }
    if (state_fd >= 0)
        close(state_fd);
    if (usb_fd >= 0)
        close(usb_fd);

    backlight_hw_on();
    return result;
}

bool system_resume(void)
{
    /* the check after waking up is over */
    int readonly = 0;
    for (int i = 0; i < storage_count; i++)
        readonly += storages[i].readonly;
    bool writable = storage_restore();

    /* The key that woke us up is not meant for anyone */
    for (int up = 0, i = 0; up < 3 && i < 3*HZ; i += 2)
    {
        sleep(2);
        if (button_status() != BUTTON_NONE || gpio_get(GPIO_POWER_KEY))
            up = 0;
        else
            up++;
    }

    if (report[0])
        fprintf(stderr, "%s before and %d ms after, read-only %d of %d\n",
                report, check_time, readonly, storage_count);

    sd_resume();

    /* same order as at startup, the outputs stay muted until stable */
    audiohw_preinit();
    pcm_alsa_resume();
    audiohw_postinit();

    backlight_on_ignore(false, 0);
    backlight_on();
    return writable;
}

bool suspend_card_busy(void)
{
    return sd_resume_busy();
}
