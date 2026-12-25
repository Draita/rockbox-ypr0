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

/* One suspend-to-RAM test for the Samsung YP-R0:
 *     sleeptest <log on /mnt/media0> standby|mem
 * Must run from /tmp, nothing is read from storage right after waking.
 * The exit codes are in the enum below. */

#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/fb.h>
#include <linux/rtc.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#include "font.h"

#ifdef TEST_HEADER /* replaces devices and system calls, for tests on a PC */
#include TEST_HEADER
#endif
#ifndef ROOT
#define ROOT ""
#endif

#define STATE_FILE    ROOT "/sys/power/state"
#define BACKLIGHT     ROOT "/sys/devices/platform/afe.0/bli"
#define DROP_CACHES   ROOT "/proc/sys/vm/drop_caches"
#define MOUNTS        ROOT "/proc/mounts"
#define INTERRUPTS    ROOT "/proc/interrupts"
#define FB_DEVICE     ROOT "/dev/fb0"
#define AFE_DEVICE    ROOT "/dev/afe"
#define USB_DEVICE    ROOT "/dev/minivet"
#define GPIO_DEVICE   ROOT "/dev/r0GPIO"
#define KEY_DEVICE    ROOT "/dev/r0Btn"
#define RTC_DEVICE    ROOT "/dev/rtc0"
#define MEDIA0        "/mnt/media0"
#define CARD          "/mnt/mmc"
#define TMP_LOG       ROOT "/tmp/sleep-test.txt"
#define CARD_LOG      ROOT CARD "/sleep-test.txt"

#define MIN_BATTERY   3623    /* mV, 40% in powermgmt-ypr0.c */
#define ALARM_S       180
#define CHECK_MS      20000   /* per storage check */
#define CARD_MS       12000   /* for the card to be found again */
#define MAX_READ      (2 << 20)
#define CARD_READ     (1 << 20)
#define MAX_LOG       (256 << 10)

enum {
    R_PASS = 0,
    R_USAGE = 2,
    R_LOG = 3,          /* refused: log can't be written */
    R_NO_MODE = 4,      /* refused: kernel doesn't offer this mode */
    R_POWER = 5,        /* refused: external power, or can't tell */
    R_BATTERY = 6,      /* refused: battery low, or can't tell */
    R_SETUP = 7,        /* refused: something else isn't as expected */
    R_CARD_BUSY = 8,    /* refused: card can't be unmounted */
    R_KEYS = 9,         /* refused: button not released */
    R_FS_BUSY = 10,     /* refused: internal storage can't be read-only */
    R_REJECTED = 11,    /* kernel returned an error, storage is fine */
    R_NO_SLEEP = 12,    /* kernel says OK, but there was no sleep */
    R_CARD_LOST = 13,   /* slept and woke, but the card doesn't work */
    R_STORAGE = 20      /* internal storage doesn't work any more */
};

/* Shared with the child processes */
static struct shared {
    int log_len;
    char log[128 << 10];
    struct result { int ok; unsigned crc; int bytes, ms, cached; } res;
} *sh;

static int tmp_fd = -1, log_fd = -1, log_failed;
static const char *log_path;
static unsigned char iobuf[65536];

/* ---- time ---- */

static long long clock_ms(int id)
{
    struct timespec t = { 0, 0 };

    syscall(SYS_clock_gettime, id, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}
#ifndef real_ms
#define real_ms() clock_ms(CLOCK_REALTIME)
#endif
#define mono_ms() clock_ms(CLOCK_MONOTONIC)

/* ---- log: in memory, in /tmp and on the internal storage while open ---- */

static int write_all(int fd, const char *s, int len)
{
    while (len > 0)
    {
        int n = write(fd, s, len);

        if (n <= 0)
            return -1;
        s += n;
        len -= n;
    }
    return 0;
}

static void log_raw(const char *s, int len)
{
    int room = (int)sizeof sh->log - sh->log_len;

    if (len > room)
        len = room;
    memcpy(sh->log + sh->log_len, s, len);
    sh->log_len += len;
    if (tmp_fd >= 0)
        write_all(tmp_fd, s, len);
    if (log_fd >= 0 && (write_all(log_fd, s, len) || fsync(log_fd)))
        log_failed = 1;
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    char line[512];
    long long ms = mono_ms();
    va_list ap;
    int len = snprintf(line, sizeof line, "%lld.%03d ", ms / 1000,
                       (int)(ms % 1000));

    va_start(ap, fmt);
    len += vsnprintf(line + len, sizeof line - len - 1, fmt, ap);
    va_end(ap);
    if (len > (int)sizeof line - 2)
        len = sizeof line - 2;
    for (char *p = line; (p = strchr(p, '\n')); )
        *p = ' ';
    line[len++] = '\n';
    log_raw(line, len);
}

static int read_text(const char *path, char *buf, int size)
{
    int fd = open(path, O_RDONLY), len = 0, n;

    buf[0] = 0;
    if (fd < 0)
        return -1;
    while (len < size - 1 && (n = read(fd, buf + len, size - 1 - len)) > 0)
        len += n;
    close(fd);
    buf[len] = 0;
    return len;
}

static int write_text(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY), ok;

    if (fd < 0)
        return -1;
    ok = write(fd, s, strlen(s)) == (int)strlen(s);
    close(fd);
    return ok ? 0 : -1;
}

/* ---- screen ---- */

static unsigned char *fb;
static int fb_fd = -1, fb_pitch, fb_bytes;

static int open_screen(void)
{
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    unsigned long start, size;
    void *map;

    fb_fd = open(FB_DEVICE, O_RDWR);
    if (fb_fd < 0 || ioctl(fb_fd, FBIOGET_VSCREENINFO, &var))
        return -1;
    if (var.bits_per_pixel != 24)
    {
        /* same as Rockbox; if this fails the current format is used */
        var.bits_per_pixel = 24;
        ioctl(fb_fd, FBIOPUT_VSCREENINFO, &var);
        if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &var))
            return -1;
    }
    if (ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix))
        return -1;
    fb_bytes = var.bits_per_pixel / 8;
    fb_pitch = fix.line_length;
    if (var.xres < 240 || var.yres < 320 || fb_bytes < 2 || fb_bytes > 4 ||
        fb_pitch < 240 * fb_bytes || fb_pitch > 16384 || var.yoffset > 4096)
        return -1;
    start = (unsigned long)var.yoffset * fb_pitch;
    size = start + 320UL * fb_pitch;
    if (size > fix.smem_len)
        return -1;
    map = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
    if (map == MAP_FAILED)
        return -1;
    fb = (unsigned char *)map + start;
    return 0;
}

/* '\1' switches to large text up to the end of the line */
static void show(const char *text)
{
    int y = 16;

    memset(fb, 0, 320 * fb_pitch);
    while (*text)
    {
        int scale = *text == '\1' ? (text++, 4) : 2;

        for (int x = 8; *text && *text != '\n'; text++, x += 5 * scale)
        {
            const unsigned char *glyph = font[(*text - 32) % 95u];

            if (x + 5 * scale > 240 || y + 8 * scale > 320)
                continue;
            for (int j = 0; j < 8 * scale; j++)
                for (int i = 0; i < 5 * scale; i++)
                    if (glyph[j / scale] & (0x80 >> (i / scale)))
                        memset(fb + (y + j) * fb_pitch + (x + i) * fb_bytes,
                               0xff, fb_bytes);
        }
        if (*text)
            text++;
        y += scale * 8 + 6;
    }
}

/* Writes only the brightness register, see bootmenu.c */
static void light(int on)
{
    if (write_text(BACKLIGHT, on ? "3" : "0"))
        say("backlight: error %d", errno);
}

static int blank(int mode)
{
    int ret = ioctl(fb_fd, FBIOBLANK, mode);

    if (ret)
        say("blank %d: error %d", mode, errno);
    return ret;
}

/* ---- power and buttons ---- */

static int afe_fd = -1, usb_fd = -1, gpio_fd = -1, key_fd = -1;

struct afe_req { unsigned char reg, subreg, value; } __attribute__((packed));
#define AFE_WRITE     0x40034101
#define AFE_READ      0x80034102
#define USB_POWER_PIN 0x4d03
struct gpio_info { int num, mode, val; } __attribute__((packed));
#define GPIO_GET_VAL  _IOW('G', 7, struct gpio_info)
#define PIN_POWER_KEY (32 + 16)

static int afe_read(int reg)
{
    struct afe_req r = { reg, 0, 0 };

    return ioctl(afe_fd, AFE_READ, &r) < 0 ? -1 : r.value;
}

/* mV, the way Rockbox reads it; -1 if that isn't possible */
static int battery(void)
{
    struct afe_req r = { 0x2e, 0, 3 << 4 };
    int hi, lo, mv;

    if (ioctl(afe_fd, AFE_WRITE, &r) < 0)
        return -1;
    usleep(20000);
    hi = afe_read(0x2e);
    lo = afe_read(0x2f);
    if (hi < 0 || lo < 0)
        return -1;
    mv = ((hi & 3) << 8 | lo) * 5;
    return mv < 3000 || mv > 4400 ? -1 : mv;
}

/* 0 none, 1 present, -1 unknown. First the pin that also makes the kernel
 * refuse to sleep, then what the power chip says about charger and USB. */
static int ext_power(void)
{
    int pin = ioctl(usb_fd, USB_POWER_PIN, 0), chip = afe_read(0x25);

    if (pin < 0 || pin > 1 || chip < 0)
        return -1;
    return pin || (chip & 0x28);
}

/* 0 all released, -1 unknown */
static int keys(void)
{
    struct gpio_info info = { PIN_POWER_KEY, 0, 0 };
    unsigned char code = 0;
    int pin = ioctl(gpio_fd, GPIO_GET_VAL, &info);

    if (pin < 0 || read(key_fd, &code, 1) < 0)
        return -1;
    return pin || code;
}

/* All buttons up for 0.5 s, waits up to 15 s */
static int wait_released(void)
{
    long long end = mono_ms() + 15000;

    for (int up = 0; up < 10; usleep(50000))
    {
        int k = keys();

        if (k < 0 || mono_ms() > end)
            return -1;
        up = k ? 0 : up + 1;
    }
    return 0;
}

/* ---- mounts ---- */

struct fs { char dev[64], dir[64]; unsigned long flags; int changed; };
static struct fs card, nand[4];
static int nands;

static int has_option(const char *opts, const char *name)
{
    size_t len = strlen(name);

    for (; opts; opts = strchr(opts, ','), opts = opts ? opts + 1 : 0)
        if (!strncmp(opts, name, len) && (!opts[len] || opts[len] == ','))
            return 1;
    return 0;
}

/* Finds the card and all writable internal file systems.
 * Returns the number of mounts of a card, -1 for an error */
static int find_mounts(void)
{
    static const struct { const char *name; unsigned long flag; } known[] = {
        { "ro", MS_RDONLY }, { "nosuid", MS_NOSUID }, { "nodev", MS_NODEV },
        { "noexec", MS_NOEXEC }, { "sync", MS_SYNCHRONOUS },
        { "noatime", MS_NOATIME }, { "nodiratime", MS_NODIRATIME },
    };
    static char text[8192];
    char type[32], opts[256];
    int cards = 0, len = read_text(MOUNTS, text, sizeof text);

    nands = 0;
    if (len <= 0 || len == (int)sizeof text - 1)
        return -1;
    for (char *line = strtok(text, "\n"); line; line = strtok(0, "\n"))
    {
        struct fs f = { .changed = 0 };
        int known_dev = 0;

        if (sscanf(line, "%63s %63s %31s %255s", f.dev, f.dir, type, opts) != 4)
            continue;
        for (unsigned i = 0; i < sizeof known / sizeof *known; i++)
            if (has_option(opts, known[i].name))
                f.flags |= known[i].flag;
        if (!strncmp(f.dev, "/dev/mmcblk", 11))
        {
            cards++;
            if (strcmp(f.dir, CARD) || strcmp(type, "vfat"))
                return -1;
            card = f;
        }
        else if (!strncmp(f.dev, "/dev/stl", 8) && !(f.flags & MS_RDONLY))
        {
            for (int i = 0; i < nands; i++)
                known_dev |= !strcmp(nand[i].dev, f.dev);
            if (known_dev)
                continue;   /* bind mount */
            if (nands == 4)
                return -1;
            nand[nands++] = f;
        }
    }
    return cards;
}

/* ro 1: read-only, 0: back to how it was. FAT ignores the options string. */
static int remount(int ro)
{
    for (int i = 0; i < nands; i++)
    {
        struct fs *f = &nand[i];

        if (f->changed == ro)
            continue;
        if (mount(f->dev, f->dir, "vfat",
                  MS_REMOUNT | f->flags | (ro ? MS_RDONLY : 0), 0))
        {
            say("remount %s %s: error %d", f->dir, ro ? "ro" : "rw", errno);
            return -1;
        }
        f->changed = ro;
    }
    return 0;
}

/* Same as starter.sh: vfat without options */
static int mount_card(void)
{
    return mount(card.dev, card.dir, "vfat", card.flags, 0);
}

/* ---- storage checks, these run in a child process ---- */

static unsigned crc_add(unsigned crc, const unsigned char *p, int len)
{
    crc = ~crc;
    while (len--)
    {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
    }
    return ~crc;
}

/* ms is the time spent reading only */
static int checksum(const char *path, int max)
{
    struct result r = { 0, 0, 0, 0, -1 };
    long long t = mono_ms();
    int fd = open(path, O_RDONLY), n = 0;
    struct stat st;

    if (fd < 0)
        return -1;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0)
    {
        /* count the pages that wouldn't come from the storage */
        static unsigned char vec[MAX_READ / 4096];
        size_t len = st.st_size < max ? st.st_size : max;
        void *map = mmap(0, len, PROT_READ, MAP_SHARED, fd, 0);

        if (map != MAP_FAILED)
        {
            if (!mincore(map, len, vec))
                for (size_t i = r.cached = 0; i < (len + 4095) / 4096; i++)
                    r.cached += vec[i] & 1;
            munmap(map, len);
        }
    }
    while (r.bytes < max && (n = read(fd, iobuf, sizeof iobuf)) > 0)
    {
        r.ms += mono_ms() - t;
        r.crc = crc_add(r.crc, iobuf, n);
        r.bytes += n;
        t = mono_ms();
    }
    close(fd);
    r.ok = n >= 0 && r.bytes > 0;
    sh->res = r;
    return r.ok ? 0 : -1;
}

/* Runs fn(arg) in a child. Returns its exit code, -1 if it hangs or crashes.
 * A hanging child can be stuck in the kernel, so never wait for it. */
static int run_child(int (*fn)(void *), void *arg, int timeout)
{
    long long end = mono_ms() + timeout;
    int status;
    pid_t pid;

    memset(&sh->res, 0, sizeof sh->res);
    pid = fork();
    if (!pid)
    {
        munlockall();   /* else each mmap reads the file first */
        _exit(fn(arg) ? 1 : 0);
    }
    if (pid < 0)
        return -1;
    for (;;)
    {
        pid_t p = waitpid(pid, &status, WNOHANG);

        if (p == pid)
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (p < 0 || mono_ms() > end)
            break;
        usleep(20000);
    }
    kill(pid, SIGKILL);
    say("no answer within %d s", timeout / 1000);
    return -1;
}

struct sample { char path[96]; int max; struct result res; };
static struct sample s_media, s_root, s_card, s_log;

static int do_checksum(void *arg)
{
    struct sample *s = arg;

    return checksum(s->path, s->max);
}

static int take_sample(struct sample *s, const char *path, int max)
{
    int ret;

    snprintf(s->path, sizeof s->path, "%s%s", ROOT, path);
    s->max = max;
    if (access(s->path, R_OK))
        return -1;
    ret = run_child(do_checksum, s, CHECK_MS);
    s->res = sh->res;
    say("before: %s %d bytes crc %08x, %d ms, %d pages were cached", path,
        s->res.bytes, s->res.crc, s->res.ms, s->res.cached);
    return ret;
}

static int compare(struct sample *s, const char *when)
{
    int ret = run_child(do_checksum, s, CHECK_MS);
    struct result r = sh->res;

    if (!ret && (r.crc != s->res.crc || r.bytes != s->res.bytes))
        ret = 2;
    say("%s: %s %d bytes crc %08x, %d ms, %d pages were cached: %s",
        when, s->path, r.bytes, r.crc, r.ms, r.cached, !ret ? "same" :
        ret == 2 ? "DIFFERENT" : ret < 0 ? "STUCK" : "READ ERROR");
    return ret;
}

/* The kernel removes the card for the sleep and looks for it afterwards */
static int do_card(void *arg)
{
    long long end = mono_ms() + CARD_MS;
    struct dirent *d;
    int entries = 0;
    DIR *dir;

    (void)arg;
    while (checksum(s_card.path, s_card.max))
    {
        if (mono_ms() > end)
        {
            say("card doesn't come back: error %d", errno);
            return 1;
        }
        usleep(250000);
    }
    say("after: card %d bytes crc %08x, %d ms: %s", sh->res.bytes,
        sh->res.crc, sh->res.ms, sh->res.crc == s_card.res.crc &&
        sh->res.bytes == s_card.res.bytes ? "same" : "DIFFERENT");
    if (sh->res.crc != s_card.res.crc || sh->res.bytes != s_card.res.bytes)
        return 1;
    if (mount_card())
    {
        say("mount card: error %d", errno);
        return 1;
    }
    dir = opendir(ROOT CARD);
    if (!dir)
        return 1;
    errno = 0;
    while ((d = readdir(dir)))
        entries++;
    say("card is mounted again, %d entries, error %d", entries, errno);
    closedir(dir);
    return errno != 0;
}

static int append_log(const char *path, int from)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    int bad = fd < 0 || write_all(fd, sh->log + from, sh->log_len - from) ||
              fsync(fd);

    if (fd >= 0 && close(fd))
        bad = 1;
    return bad;
}

static int log_saved;   /* what is in the log on the internal storage */

static int do_save(void *arg)
{
    return remount(0) || append_log(arg, log_saved);
}

static int do_save_card(void *arg)
{
    return append_log(arg, 0);
}

/* ---- clock chip ---- */

static int rtc_fd = -1;

static long long rtc_seconds(void)
{
    struct rtc_time t;
    struct tm tm;

    if (ioctl(rtc_fd, RTC_RD_TIME, &t) < 0)
        return -1;
    memset(&tm, 0, sizeof tm);
    tm.tm_sec = t.tm_sec;
    tm.tm_min = t.tm_min;
    tm.tm_hour = t.tm_hour;
    tm.tm_mday = t.tm_mday;
    tm.tm_mon = t.tm_mon;
    tm.tm_year = t.tm_year;
    return timegm(&tm);
}

/* The alarm only lives as long as the device is open, the driver switches it
 * off on close. It is in the processor, the power chip isn't involved. */
static int set_alarm(void)
{
    struct rtc_wkalrm a, b;
    long long now = rtc_seconds();
    time_t at = now + ALARM_S;
    struct tm *tm = gmtime(&at);

    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    a.enabled = 1;
    a.time.tm_sec = tm->tm_sec;
    a.time.tm_min = tm->tm_min;
    a.time.tm_hour = tm->tm_hour;
    a.time.tm_mday = tm->tm_mday;
    a.time.tm_mon = tm->tm_mon;
    a.time.tm_year = tm->tm_year;
    if (now < 0 || ioctl(rtc_fd, RTC_WKALM_SET, &a) < 0 ||
        ioctl(rtc_fd, RTC_WKALM_RD, &b) < 0)
    {
        say("alarm: error %d", errno);
        return -1;
    }
    say("clock %lld, alarm set to %02d:%02d:%02d, reads back %02d:%02d:%02d",
        now, a.time.tm_hour, a.time.tm_min, a.time.tm_sec, b.time.tm_hour,
        b.time.tm_min, b.time.tm_sec);
    return a.time.tm_sec != b.time.tm_sec || a.time.tm_min != b.time.tm_min ||
           a.time.tm_hour != b.time.tm_hour ? -1 : 0;
}

/* ---- interrupt counts ---- */

#define IRQ_POWER_KEY "176:"
static char irq_before[8192], irq_after[8192];

static long irq_count(const char *text, const char *irq)
{
    const char *p = strstr(text, irq);

    return p ? strtol(p + strlen(irq), 0, 10) : -1;
}

static void log_irq_changes(void)
{
    say("interrupts that changed (after):");
    for (char *line = strtok(irq_after, "\n"); line; line = strtok(0, "\n"))
        if (!strstr(irq_before, line))
        {
            log_raw(line, strlen(line));
            log_raw("\n", 1);
        }
}

/* ---- main ---- */

/* After waking also done in a child process, a driver could hang */
static int do_screen_on(void *arg)
{
    int ret = blank(FB_BLANK_UNBLANK);

    show(arg);
    light(1);
    return ret;
}

static int do_power(void *arg)
{
    (void)arg;
    say("battery %d mV, external power %d", battery(), ext_power());
    return 0;
}

static int restore(void)
{
    int bad;

    if (rtc_fd >= 0)
        close(rtc_fd);
    bad = remount(0);
    if (bad)
        say("internal storage stays read-only");
    if (card.changed && mount_card())
        say("mount card: error %d", errno);
    if (log_fd < 0 && log_path && append_log(log_path, log_saved))
        say("log: error %d", errno);
    return bad;
}

/* The internal storage can't be trusted: leave it as it is, start nothing */
static void storage_failed(const char *title) __attribute__((noreturn));
static void storage_failed(const char *title)
{
    char text[256];

    snprintf(text, sizeof text, "%s\1storage\n\1failed\n\nHold the power key,\n"
             "or use the reset hole.\n\nYour files were not\nbeing written.",
             title);
    if (fb)
    {
        blank(FB_BLANK_UNBLANK);
        show(text);
        light(1);
        sleep(10);
    }
    exit(R_STORAGE);    /* the message stays */
}

/* Nothing has slept yet: undo everything and stop */
static void refuse(int code, const char *why) __attribute__((noreturn));
static void refuse(int code, const char *why)
{
    char text[256];

    say("REFUSED, code %d: %s", code, why);
    if (restore())
        storage_failed("\1No test,\n");
    if (fb)
    {
        snprintf(text, sizeof text, "\1No test\n\n%s\n\nNothing was changed.\n\n"
                 "Code %d", why, code);
        blank(FB_BLANK_UNBLANK);
        show(text);
        light(1);
        sleep(6);
        show("");
        light(0);
    }
    exit(code);
}

static void check_power(void)
{
    int p = ext_power();

    if (p < 0)
        refuse(R_POWER, "Can't tell if USB\npower is connected");
    if (p)
        refuse(R_POWER, "Unplug the USB cable\nor charger");
}

static void open_log(void)
{
    struct stat st;
    int fd;

    if (strncmp(log_path, ROOT MEDIA0 "/", strlen(ROOT MEDIA0 "/")))
        refuse(R_USAGE, "The log must be on\n" MEDIA0);
    fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0 && (fstat(fd, &st) || !S_ISREG(st.st_mode) ||
        (st.st_size > MAX_LOG && ftruncate(fd, 0)) ||
        write_all(fd, sh->log, sh->log_len) || fsync(fd)))
    {
        close(fd);
        fd = -1;
    }
    if (fd < 0)
    {
        int err = errno;

        log_path = 0;
        say("log: error %d", err);
        refuse(R_LOG, "Can't write the log");
    }
    log_fd = fd;
}

int main(int argc, char **argv)
{
    static const char *const media_files[] = { MEDIA0 "/.rockbox/rockbox.1",
        MEDIA0 "/.rockbox/rockbox.2", MEDIA0 "/.rockbox/rockbox" };
    static const char *const root_files[] = { "/usr/local/bin/bc",
        "/lib/lib_divx_drm_arm11_elinux.so", "/sbin/ldconfig" };
    static char text[16384];
    const char *mode, *woken = "unknown";
    int state_fd, ret, err, mv, i, cards, stuck, card_bad = 0, code;
    long long mono, real, rtc = -1, rtc_start = -1, slept;
    long irqs;

    sh = mmap(0, sizeof *sh, PROT_READ | PROT_WRITE,
              MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (sh == MAP_FAILED)
        return R_SETUP;
    if (argc != 3 || (strcmp(argv[2], "standby") && strcmp(argv[2], "mem")))
    {
        fprintf(stderr, "usage: sleeptest <log> standby|mem\n");
        return R_USAGE;
    }
    mode = argv[2];
    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    tmp_fd = open(TMP_LOG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    say("=== sleep test, mode %s", mode);

    /* checks that change nothing */
    if (mlockall(MCL_CURRENT | MCL_FUTURE))
        refuse(R_SETUP, "Can't lock the memory");
    if (open_screen())
        refuse(R_SETUP, "Can't use the screen");
    blank(FB_BLANK_UNBLANK);
    show("\1Sleep test\n\nChecking...");
    light(1);
    log_path = argv[1];
    open_log();
    state_fd = open(STATE_FILE, O_RDWR);
    if (state_fd < 0 || (i = read(state_fd, text, 200)) < 0)
        i = 0;
    text[i] = 0;
    for (char *p = strtok(text, " \n"); p; p = strtok(0, " \n"))
        if (!strcmp(p, mode))
            i = -1;
    if (i >= 0)
        refuse(R_NO_MODE, "The system can't do\nthis kind of sleep");
    afe_fd = open(AFE_DEVICE, O_RDWR);
    usb_fd = open(USB_DEVICE, O_RDWR);
    gpio_fd = open(GPIO_DEVICE, O_RDWR);
    key_fd = open(KEY_DEVICE, O_RDONLY);
    check_power();
    mv = battery();
    say("battery %d mV", mv);
    if (mv < 0)
        refuse(R_BATTERY, "Can't read the battery");
    if (mv < MIN_BATTERY)
        refuse(R_BATTERY, "Battery is below 40%\nCharge it first");
    if (keys() < 0)
        refuse(R_SETUP, "Can't read the buttons");
    rtc_fd = open(RTC_DEVICE, O_RDONLY | O_NONBLOCK);
    if (rtc_fd >= 0)
        rtc_start = rtc_seconds();
    else if (errno != ENOENT && errno != ENODEV && errno != ENXIO)
        refuse(R_SETUP, "The clock is in use");
    if (rtc_fd < 0)
        say("no clock device, only the power key can wake the player");
    cards = find_mounts();
    if (cards < 0 || cards > 1)
        refuse(R_SETUP, "Unexpected mounts");
    for (i = ret = 0; i < nands; i++)
        ret |= !strcmp(nand[i].dir, MEDIA0);
    if (!ret)
        refuse(R_SETUP, MEDIA0 " is not\nmounted for writing");

    /* card */
    show("\1Sleep test\n\nPreparing...");
    sync();
    if (cards)
    {
        say("unmount %s from " CARD, card.dev);
        if (umount(CARD))
        {
            say("unmount: error %d", errno);
            refuse(R_CARD_BUSY, "The card is in use");
        }
        card.changed = 1;
        if (take_sample(&s_card, card.dev, CARD_READ))
            refuse(R_SETUP, "Can't read the card");
    }
    else
        say("no card mounted");

    /* internal storage */
    write_text(DROP_CACHES, "3");
    for (i = 0, ret = -1; i < 3 && ret; i++)
        ret = take_sample(&s_media, media_files[i], MAX_READ);
    if (ret)
        refuse(R_SETUP, "Can't read a test file\non " MEDIA0);
    for (i = 0, ret = -1; i < 3 && ret; i++)
        ret = take_sample(&s_root, root_files[i], MAX_READ);
    if (ret)
        refuse(R_SETUP, "Can't read a test file\nof the system");

    for (i = 5; i > 0; i--)
    {
        snprintf(text, sizeof text, "\1Sleeping\n\1in %d...\n\n"
                 "Release all buttons.\n\nThe screen goes dark.\n"
                 "Wait 20 seconds, then\ntap the power key.\n%s", i, rtc_fd < 0
                 ? "" : "Without a tap it wakes\nafter 3 minutes.");
        show(text);
        sleep(1);
    }
    if (wait_released())
        refuse(R_KEYS, "A button is held down");
    check_power();
    if (rtc_fd >= 0)
    {
        if (rtc_start < 0 || rtc_seconds() <= rtc_start)
            refuse(R_SETUP, "The clock doesn't run");
        if (set_alarm())
            refuse(R_SETUP, "Can't set the alarm");
    }
    read_text(INTERRUPTS, irq_before, sizeof irq_before);
    say("interrupts before:");
    log_raw(irq_before, strlen(irq_before));
    irqs = irq_count(irq_before, IRQ_POWER_KEY);

    say("next: storage read-only, screen off, write \"%s\". If this is the "
        "last line, the player didn't get through the sleep.", mode);
    if (log_failed)
        refuse(R_LOG, "Can't write the log");
    log_saved = sh->log_len;
    close(log_fd);
    log_fd = -1;
    sync();
    if (take_sample(&s_log, log_path + strlen(ROOT), MAX_READ))
        refuse(R_LOG, "Can't read the log");
    if (remount(1))
        refuse(R_FS_BUSY, "Storage is in use");
    /* Samsung's flash layer only looks at the result of its last write at the
     * next access. That has to be now and not after the sleep. */
    write_text(DROP_CACHES, "3");
    if (compare(&s_log, "written") || compare(&s_media, "written") ||
        compare(&s_root, "written"))
        storage_failed("\1No test,\n");
    write_text(DROP_CACHES, "3");   /* so the check really reads it */
    light(0);
    blank(FB_BLANK_POWERDOWN);      /* suspend does this one as well */
    if (keys())
        refuse(R_KEYS, "A button is held down");
    check_power();

    mono = mono_ms();
    real = real_ms();
    if (rtc_fd >= 0)
        rtc = rtc_seconds();
    errno = 0;
    ret = write(state_fd, mode, strlen(mode));
    err = ret < 0 ? errno : 0;
    mono = mono_ms() - mono;
    real = real_ms() - real;

    /* awake; nothing here touches the storage */
    if (run_child(do_screen_on, "\1Awake\n\nChecking the storage,\n"
                  "please wait...", 8000))
        say("the screen doesn't come back");
    say("write returned %d, error %d (%s)", ret, err, strerror(err));
    read_text(INTERRUPTS, irq_after, sizeof irq_after);
    if (rtc_fd >= 0)
    {
        unsigned long flags = 0;

        rtc = rtc_seconds() - rtc;
        if (read(rtc_fd, &flags, sizeof flags) > 0 && (flags & RTC_AF))
            woken = "clock";
        close(rtc_fd);      /* switches the alarm off */
        rtc_fd = -1;
    }
    if (*woken == 'u' && irq_count(irq_after, IRQ_POWER_KEY) > irqs)
        woken = "power key";
    /* the monotonic clock stands still during the sleep */
    slept = real - mono;
    say("passed: %lld ms by time of day, %lld ms monotonic, %lld s by clock "
        "chip: slept %lld ms", real, mono, rtc, slept);
    say("woken by: %s", woken);
    run_child(do_power, 0, 5000);
    log_irq_changes();
    i = klogctl(3, text, sizeof text - 1);
    if (i > 0)
    {
        int from = i > 8000 ? i - 8000 : 0;

        say("kernel messages:");
        log_raw(text + from, i - from);
        log_raw("\n", 1);
    }

    /* storage; after one failure the internal storage is left alone */
    stuck = compare(&s_root, "after") || compare(&s_media, "after");
    if (card.changed)
    {
        card_bad = run_child(do_card, 0, CARD_MS + CHECK_MS);
        say("card: %s", card_bad ? "FAILED" : "OK");
    }
    for (;;)
    {
        code = stuck ? R_STORAGE : err || ret < 0 ? R_REJECTED :
               slept < 1500 ? R_NO_SLEEP : card_bad ? R_CARD_LOST : R_PASS;
        say("RESULT: code %d", code);
        if (stuck || !run_child(do_save, (void *)log_path, CHECK_MS))
            break;
        say("log can't be written to the internal storage");
        stuck = 1;
    }
    if (stuck && card.changed && !card_bad &&
        run_child(do_save_card, (void *)CARD_LOG, CHECK_MS))
        say("log can't be written to the card");

    if (stuck)
        storage_failed("\1Awake, but\n");
    if (code == R_REJECTED)
        snprintf(text, sizeof text, "\1No sleep\n\nThe system refused:\n"
                 "error %d\n", err);
    else if (code == R_NO_SLEEP)
        snprintf(text, sizeof text, "\1No sleep\n\nIt returned at once.\n");
    else
        snprintf(text, sizeof text, "\1Awake\n\nSlept %lld seconds\nWoken by: "
                 "%s\n", slept / 1000, woken);
    i = strlen(text);
    snprintf(text + i, sizeof text - i, "\nStorage: OK\nCard: %s\n\nCode %d\n\n"
             "The player switches\noff. Start it normally.",
             !card.changed ? "none" : card_bad ? "FAILED" : "OK", code);
    show(text);
    sleep(8);
    show("");
    light(0);
    return code;
}
