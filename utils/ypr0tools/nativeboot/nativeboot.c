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

/* Starts a native image (no Linux) on the Samsung YP-R0:
 *     nativeboot <log on /mnt/media0> <r0native.ko> <image.r0n> <stage>
 * Must run from /tmp and is only started by hand, from the start menu. All
 * checks come first; until the very last step everything can be undone and
 * the program ends with one of the codes below. The power, button and mount
 * code is the same as in sleeptest. */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>

#include "font.h"
#include "r0native.h"
#include "../../../firmware/target/arm/imx37/ypr0n/loader-info.h"

#ifdef TEST_HEADER /* replaces devices and system calls, for tests on a PC */
#include TEST_HEADER
#else
#define init_module(image, len) syscall(SYS_init_module, image, len, "")
#define delete_module(name)     syscall(SYS_delete_module, name, O_NONBLOCK)
#endif
#ifndef ROOT
#define ROOT ""
#endif

#define BACKLIGHT     ROOT "/sys/devices/platform/afe.0/bli"
#define DROP_CACHES   ROOT "/proc/sys/vm/drop_caches"
#define MOUNTS        ROOT "/proc/mounts"
#define MODULES       ROOT "/proc/modules"
#define DEVICES       ROOT "/proc/devices"
#define PLATFORM      ROOT "/sys/devices/platform"
#define CPUFREQ       ROOT "/sys/devices/system/cpu/cpu0/cpufreq/"
#define FB_DEVICE     ROOT "/dev/fb0"
#define AFE_DEVICE    ROOT "/dev/afe"
#define USB_DEVICE    ROOT "/dev/minivet"
#define GPIO_DEVICE   ROOT "/dev/r0GPIO"
#define KEY_DEVICE    ROOT "/dev/r0Btn"
#define NODE          ROOT "/tmp/r0native"
#define MEDIA0        "/mnt/media0"
#define CARD          "/mnt/mmc"
#define TMP_LOG       ROOT "/tmp/native-boot.txt"
#define PENDING       ROOT MEDIA0 "/native-pending"     /* for nativelog */

#define MIN_BATTERY   3623    /* mV, 40% in powermgmt-ypr0.c */
#define MAX_LOG       (256 << 10)
#define WATCHDOG_S    60

enum {
    R_USAGE = 2,
    R_LOG = 3,          /* log can't be written */
    R_IMAGE = 4,        /* image or module missing or damaged */
    R_POWER = 5,        /* external power, or can't tell */
    R_BATTERY = 6,      /* battery low, or can't tell */
    R_SETUP = 7,        /* something else isn't as expected */
    R_CARD_BUSY = 8,    /* card can't be unmounted */
    R_KEYS = 9,         /* button not released */
    R_FS_BUSY = 10,     /* internal storage can't be read-only */
    R_MODULE = 11,      /* kernel module refused */
    R_CPU = 12,         /* CPU doesn't go to its fixed speed */
    R_GO = 13,          /* the last step was refused */
    R_STUCK = 20        /* internal storage stays read-only: start nothing */
};

static int tmp_fd = -1, log_fd = -1, log_failed;
static const char *log_path;
static char log_text[32 << 10];
static int log_len, log_saved;

/* ---- time ---- */

static long long clock_ms(int id)
{
    struct timespec t = { 0, 0 };

    syscall(SYS_clock_gettime, id, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}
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
    line[len++] = '\n';
    if (len > (int)sizeof log_text - log_len)
        len = sizeof log_text - log_len;
    memcpy(log_text + log_len, line, len);
    log_len += len;
    if (tmp_fd >= 0)
        write_all(tmp_fd, line, len);
    if (log_fd >= 0 && (write_all(log_fd, line, len) || fsync(log_fd)))
        log_failed = 1;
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
static int fb_fd = -1, fb_pitch, fb_bytes, fb_bgr;
static unsigned long fb_phys;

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
    fb_phys = fix.smem_start + start;
    fb_bgr = var.blue.offset < var.red.offset;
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

/* For loader-info.h, 0 = unknown. When a read fails, the kernel gives the last
 * value it had, 0 if there never was one, or 0xea without the chip's driver
 * (as3543_read_reg, c0141e24). */
static unsigned int pmu_version(void)
{
    int a = afe_read(0x20), b = afe_read(0x20);

    say("power chip, register 20: %d %d", a, b);
    return a > 0 && a != 0xea && a == b ? LOADER_PMU_KNOWN | a : 0;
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

/* ---- image ---- */

static unsigned char *image, *module;
static int image_size, module_size;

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

/* Whole file into memory, storage goes away later */
static unsigned char *read_file(const char *path, int max, int *size)
{
    int fd = open(path, O_RDONLY), len = 0, n = 0;
    unsigned char *buf = 0;
    struct stat st;

    if (fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 &&
        st.st_size <= max && (buf = malloc(st.st_size)))
    {
        while (len < st.st_size &&
               (n = read(fd, buf + len, st.st_size - len)) > 0)
            len += n;
        if (len < st.st_size)
        {
            free(buf);
            buf = 0;
        }
    }
    if (fd >= 0)
        close(fd);
    *size = len;
    return buf;
}

/* NULL if it is good */
static const char *check_image(int stage)
{
    unsigned h[5], t[2];
    int len = image_size - (int)sizeof t;

    if (len < 32)
        return "Image is too short";
    memcpy(h, image + IMAGE_MAGIC_OFFSET, sizeof h);
    memcpy(t, image + len, sizeof t);
    if (h[0] != IMAGE_MAGIC)
        return "Not a native image";
    if (h[1] != R0N_IMAGE_ADDR)
        return "Image is for another\naddress";
    if (h[2] != (unsigned)len || len > R0N_IMAGE_MAX)
        return "Image has a wrong size";
    if (h[4] != LOADER_INFO_VERSION)
        return "Image is for another\nloader version";
    if (h[3] != (stage == STAGE_ROCKBOX ? IMAGE_KIND_ROCKBOX : IMAGE_KIND_TEST))
        return "Image doesn't have\nthis stage";
    if (t[0] != IMAGE_TRAILER_MAGIC || t[1] != crc_add(0, image, len))
        return "Image is damaged";
    image_size = len;
    return 0;
}

/* ---- CPU speed ---- */

static char old_governor[32], old_rate[32];

static int governor_is(const char *name)
{
    char now[32];

    read_text(CPUFREQ "scaling_governor", now, sizeof now);
    now[strcspn(now, "\n")] = 0;
    return !strcmp(now, name);
}

/* Full speed and the voltage for it, set by the kernel's own driver */
static int fix_speed(void)
{
    char cur[32], max[32];

    read_text(CPUFREQ "scaling_governor", old_governor, sizeof old_governor);
    old_governor[strcspn(old_governor, "\n")] = 0;
    read_text(CPUFREQ "ondemand/sampling_rate", old_rate, sizeof old_rate);
    if (!*old_governor || write_text(CPUFREQ "scaling_governor", "performance") ||
        !governor_is("performance"))
        return -1;
    for (int i = 0; i < 40; i++, usleep(50000))
        if (read_text(CPUFREQ "scaling_cur_freq", cur, sizeof cur) > 0 &&
            read_text(CPUFREQ "cpuinfo_max_freq", max, sizeof max) > 0 &&
            !strcmp(cur, max))
        {
            say("cpu: %d kHz, governor was %s", atoi(cur), old_governor);
            return 0;
        }
    return -1;
}

static void restore_speed(void)
{
    if (!*old_governor)
        return;
    if (write_text(CPUFREQ "scaling_governor", old_governor))
        say("governor: error %d", errno);
    if (*old_rate && write_text(CPUFREQ "ondemand/sampling_rate", old_rate))
        say("sampling rate: error %d", errno);
}

/* The hardware can also ask for another bus speed: "enable" of the devices
 * mxc_dvfsper and mxc_dvfs_core (c00356f4, c0035acc) */
static struct dvfs { char path[160]; int stopped; } dvfs[2];

static int stop_dvfs(void)
{
    struct dirent *d;
    int found = 0;
    DIR *dir = opendir(PLATFORM);

    if (!dir)
        return -1;
    while (found < 2 && (d = readdir(dir)))
    {
        struct dvfs *v = &dvfs[found];
        char text[64];

        if (strncmp(d->d_name, "mxc_dvfs", 8) || strlen(d->d_name) > 40)
            continue;
        snprintf(v->path, sizeof v->path, PLATFORM "/%.40s/enable",
                 d->d_name);
        if (read_text(v->path, text, sizeof text) <= 0)
            continue;
        found++;
        say("%s: %s", d->d_name, text);
        if (strstr(text, "enabled"))
        {
            v->stopped = 1;
            if (write_text(v->path, "0") ||
                read_text(v->path, text, sizeof text) <= 0 ||
                strstr(text, "enabled"))
            {
                closedir(dir);
                return -1;
            }
        }
    }
    closedir(dir);
    return 0;
}

static void restore_dvfs(void)
{
    for (int i = 0; i < 2; i++)
        if (dvfs[i].stopped && write_text(dvfs[i].path, "1"))
            say("%s: error %d", dvfs[i].path, errno);
}

/* ---- kernel module ---- */

static int dev_fd = -1, module_loaded, pending;

static int load_module(void)
{
    char text[4096], *p;
    int num;

    if (init_module(module, module_size))
    {
        say("module: error %d", errno);
        return -1;
    }
    module_loaded = 1;
    if (read_text(DEVICES, text, sizeof text) <= 0 ||
        !(p = strstr(text, " " R0N_DEVICE "\n")))
        return -1;
    while (p > text && p[-1] != '\n')
        p--;
    num = atoi(p);
    unlink(NODE);
    if (num <= 0 || mknod(NODE, S_IFCHR | 0600, makedev(num, 0)) ||
        (dev_fd = open(NODE, O_RDWR)) < 0)
    {
        say("device %d: error %d", num, errno);
        return -1;
    }
    return 0;
}

/* ---- main ---- */

static int append_log(void)
{
    int fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    int bad = fd < 0 ||
              write_all(fd, log_text + log_saved, log_len - log_saved) ||
              fsync(fd);

    if (fd >= 0 && close(fd))
        bad = 1;
    return bad;
}

/* Back to how it was. Returns -1 if the internal storage can't be used. */
static int restore(void)
{
    int ret;

    if (dev_fd >= 0)
        close(dev_fd);      /* frees the copy of the image */
    unlink(NODE);
    if (module_loaded && delete_module(R0N_DEVICE))
        say("module stays loaded: error %d", errno);
    restore_dvfs();
    restore_speed();
    ret = remount(0);
    if (card.changed && mount(card.dev, card.dir, "vfat", card.flags, 0))
        say("mount card: error %d", errno);
    if (ret)
        return ret;
    if (pending)
        unlink(PENDING);
    if (log_fd < 0 && log_path && append_log())
        say("log: error %d", errno);
    return 0;
}

/* Nothing was started: undo everything and stop */
static void refuse(int code, const char *why) __attribute__((noreturn));
static void refuse(int code, const char *why)
{
    char text[256];

    say("REFUSED, code %d: %s", code, why);
    if (restore())
        code = R_STUCK;
    if (fb)
    {
        snprintf(text, sizeof text, "\1Not started\n\n%s\n\n%s\n\nCode %d", why,
                 code == R_STUCK ? "Storage stays read-only.\nHold the power key."
                                 : "Nothing was changed.", code);
        show(text);
        light(1);
        sleep(6);
        if (code != R_STUCK)
        {
            show("");
            light(0);
        }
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
    {
        log_path = 0;
        refuse(R_USAGE, "The log must be on\n" MEDIA0);
    }
    fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0 && (fstat(fd, &st) || !S_ISREG(st.st_mode) ||
        (st.st_size > MAX_LOG && ftruncate(fd, 0)) ||
        write_all(fd, log_text, log_len) || fsync(fd)))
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
    static const char *const names[] = { "Hello", "Core", "Screen", "SD card",
                                         "Audio", "Sleep", "Rockbox" };
    static char text[4096];
    struct r0n_load req;
    const char *bad;
    char first[128];
    int stage, mv, i, cards, has_media0 = 0;

    if (argc != 5 || argv[4][0] < '0' || argv[4][0] > '6' || argv[4][1])
    {
        fprintf(stderr, "usage: nativeboot <log> <r0native.ko> <image> 0-6\n");
        return R_USAGE;
    }
    stage = argv[4][0] - '0';
    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    tmp_fd = open(TMP_LOG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    say("=== native stage %d (%s) from %s", stage, names[stage], argv[3]);

    /* checks that change nothing */
    if (mlockall(MCL_CURRENT | MCL_FUTURE))
        refuse(R_SETUP, "Can't lock the memory");
    if (open_screen())
        refuse(R_SETUP, "Can't use the screen");
    /* does nothing if the screen is on; it must stay on for the image */
    ioctl(fb_fd, FBIOBLANK, FB_BLANK_UNBLANK);
    snprintf(text, sizeof text, "\1Native\n\1%s\n\nChecking...", names[stage]);
    show(text);
    light(1);
    log_path = argv[1];
    open_log();
    image = read_file(argv[3], R0N_IMAGE_MAX + 8, &image_size);
    module = read_file(argv[2], 1 << 20, &module_size);
    if (!image || !module)
        refuse(R_IMAGE, !image ? "Can't read the image" : "Can't read the module");
    bad = check_image(stage);
    if (bad)
        refuse(R_IMAGE, bad);
    say("image: %d bytes, crc %08x", image_size, crc_add(0, image, image_size));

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
    /* the USB controller writes to memory by itself */
    if (read_text(MODULES, text, sizeof text) <= 0 ||
        strstr(text, "arcotg_udc ") || strstr(text, "g_file_storage "))
        refuse(R_SETUP, "USB was used. Switch\noff, unplug, start again");
    cards = find_mounts();
    if (cards < 0 || cards > 1)
        refuse(R_SETUP, "Unexpected mounts");
    for (i = 0; i < nands; i++)
        has_media0 |= !strcmp(nand[i].dir, MEDIA0);
    if (!has_media0)
        refuse(R_SETUP, MEDIA0 " is not\nmounted for writing");

    /* The module makes its own copy. This changes nothing either. */
    sync();
    write_text(DROP_CACHES, "3");
    if (load_module())
        refuse(R_MODULE, "The kernel module\ndoesn't load");
    memset(&req, 0, sizeof req);
    snprintf(first, sizeof first, "loader: stage %d (%s), %d mV\n", stage,
             names[stage], mv);
    req.struct_size = sizeof req;
    req.info_version = LOADER_INFO_VERSION;
    req.size = image_size;
    req.crc = crc_add(0, image, image_size);
    req.image = image;
    req.log = first;
    req.log_len = strlen(first);
    req.timeout = WATCHDOG_S;
    req.stage = stage;
    req.battery_mv = mv;
    req.pmu_version = pmu_version();
    req.fb_addr = fb_phys;
    req.fb_stride = fb_pitch;
    req.fb_bpp = fb_bytes * 8;
    req.flags = LOADER_FLAG_FB | (fb_bgr ? LOADER_FLAG_FB_BGR : 0);
    say("screen at %08lx, %d bytes per line, %d bits, %s", fb_phys, fb_pitch,
        fb_bytes * 8, fb_bgr ? "blue first" : "red first");
    if (ioctl(dev_fd, R0N_LOAD, &req))
    {
        say("load: error %d", errno);
        refuse(R_MODULE, "The kernel module\nrefuses the image");
    }

    for (i = 5; i > 0; i--)
    {
        snprintf(text, sizeof text, "\1%s\n\1in %d...\n\nRelease all buttons.\n\n"
                 "If nothing works, wait\n60 seconds. When the\nscreen goes dark, hold\n"
                 "Power for 2 seconds.\n\nLast resort: hold Power\nfor 15 seconds.",
                 names[stage], i);
        show(text);
        sleep(1);
    }
    if (wait_released())
        refuse(R_KEYS, "A button is held down");
    check_power();

    /* storage */
    if (cards)
    {
        say("unmount %s", card.dev);
        if (umount(card.dir))
        {
            say("unmount: error %d", errno);
            refuse(R_CARD_BUSY, "The card is in use");
        }
        card.changed = 1;
    }
    i = open(PENDING, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (i < 0 || write_all(i, first, strlen(first)) || fsync(i))
        refuse(R_LOG, "Can't write a file");
    close(i);
    pending = 1;
    say("next: storage read-only, start of the image. If this is the last "
        "line, it was started or hung here.");
    if (log_failed)
        refuse(R_LOG, "Can't write the log");
    log_saved = log_len;
    close(log_fd);
    log_fd = -1;
    sync();
    if (remount(1))
        refuse(R_FS_BUSY, "Storage is in use");
    if (fix_speed() || stop_dvfs())
        refuse(R_CPU, "The CPU speed can't\nbe fixed");
    /* whatever a driver still does after the sync */
    sleep(1);
    if (keys())
        refuse(R_KEYS, "A button is held down");
    check_power();
    snprintf(text, sizeof text, "\1%s\n\nStarting...", names[stage]);
    show(text);

    ioctl(dev_fd, R0N_GO, 0);
    say("go: error %d", errno);
    refuse(R_GO, "The last step was\nrefused");
}
