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

/* Start menu for the Samsung YP-R0, runs just before Rockbox:
 *     bootmenu <menu.txt> <choice-file>
 * It only shows up if the User button is held.
 * Exit codes: 0 no choice, 10 choice written to the file, 1 error */

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>

#include ART /* font_big, font_small, bg_palette, bg_pixels: see mkart.py */

#define GPIO_DEVICE   "/dev/r0GPIO"
#define FB_DEVICE     "/dev/fb0"
#define BACKLIGHT     "/sys/devices/platform/afe.0/bli"
/* 0-10. The afe module turns 3 into register value 4, which is Rockbox's
 * DEFAULT_BRIGHTNESS_SETTING, and writes nothing but that register. */
#define BRIGHTNESS    "3"

#define POLL_MS       20
#define TIMEOUT_MS    20000   /* without a press */
#define ALARM_S       28      /* same, in case the loop itself gets stuck */
#define TOTAL_MS      100000  /* a button that keeps bouncing can't go on */

#define EXIT_NOTHING  0
#define EXIT_FAILED   1
#define EXIT_CHOSEN   10

#define LCD_W         240
#define LCD_H         320
#define MAX_ENTRIES   8
#define MAX_LINE      256
#define LIST_X        6
#define LIST_Y        98
#define LIST_W        228
#define LIST_H        162

/* ---- buttons: only the ioctl that reads a pin is used ---- */

struct gpio_info { int num, mode, val; } __attribute__((packed));
#define GPIO_GET_VAL  _IOW('G', 7, struct gpio_info)
#define GPIO2(n)      (32 + (n))
#define GPIO3(n)      (64 + (n))

enum { KEY_UP, KEY_DOWN, KEY_CENTRE, KEY_COUNT };
#define PIN_USER      GPIO2(30)
static const int key_pin[KEY_COUNT] = { GPIO3(9), GPIO3(8), GPIO3(5) };
/* polls since the last time it was seen down, a press counts from REARM */
static int key_up_polls[KEY_COUNT];
#define REARM         3

static int gpio_fd;

/* 1 pressed, 0 not pressed, -1 error */
static int pressed(int pin)
{
    struct gpio_info info = { pin, 0, 0 };
    int val = ioctl(gpio_fd, GPIO_GET_VAL, &info);

    return val < 0 ? -1 : val == 0;
}

/* Pressed on two reads 5 ms apart */
static int pressed_twice(int pin)
{
    int val = pressed(pin);

    if (val == 1)
    {
        usleep(5000);
        val = pressed(pin);
    }
    return val;
}

/* Returns a newly pressed key, KEY_COUNT for none, -1 for an error. A key that
 * is held from the start doesn't count until it was released. */
static int read_keys(void)
{
    int found = KEY_COUNT;

    for (int i = 0; i < KEY_COUNT; i++)
    {
        int down = pressed_twice(key_pin[i]);

        if (down < 0)
            return -1;
        if (!down)
        {
            if (key_up_polls[i] < REARM)
                key_up_polls[i]++;
            continue;
        }
        if (key_up_polls[i] == REARM)
            found = i;
        key_up_polls[i] = 0;
    }
    return found;
}

static long now_ms(void)
{
    struct timespec t = { 0, 0 };

    syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &t);
    return (t.tv_sec % 1000000) * 1000 + t.tv_nsec / 1000000;
}

/* ---- menu.txt ---- */

static struct { char name[MAX_LINE], action[MAX_LINE]; } entry[MAX_ENTRIES];
static int entries;

static char *trim(char *s)
{
    char *end = s + strlen(s);

    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
        *--end = 0;
    while (*s == ' ' || *s == '\t')
        s++;
    return s;
}

static void add_entry(char *line)
{
    static const char valid[] = "abcdefghijklmnopqrstuvwxyz"
                                "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-";
    char *name = trim(line), *action = strchr(line, '|'), *out;

    if (*name == '#' || !action || entries == MAX_ENTRIES)
        return;

    *action = 0;
    action = trim(action + 1);
    name = trim(name);
    if (!*name || !*action || action[strspn(action, valid)])
        return;

    strcpy(entry[entries].action, action);
    out = entry[entries++].name;
    for (; *name; name++)
    {
        unsigned char c = *name;

        if (c >= 0x80 && c < 0xc0)
            continue;   /* rest of a UTF-8 character */
        *out++ = c < 0x20 || c > 0x7e ? '?' : c;
    }
    *out = 0;
}

static void load_menu(const char *path)
{
    static char buf[32768];
    char line[MAX_LINE];
    struct stat st;
    int size = 0, len = 0, n, i = 0;
    int fd = open(path, O_RDONLY | O_NONBLOCK);

    if (fd < 0)
        return;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode))
        while (size < (int)sizeof buf &&
               (n = read(fd, buf + size, sizeof buf - size)) > 0)
            size += n;
    close(fd);

    if (size >= 3 && !memcmp(buf, "\xef\xbb\xbf", 3))
        i = 3;
    for (; i <= size; i++)
    {
        /* what follows after a full buffer may be half a line */
        if (i == size && size == (int)sizeof buf)
            break;
        if (i == size || buf[i] == '\n')
        {
            if (len < MAX_LINE) /* longer ones are skipped */
            {
                line[len] = 0;
                add_entry(line);
            }
            len = 0;
        }
        else
        {
            if (len < MAX_LINE)
                line[len] = buf[i] ? buf[i] : '?';
            len++;
        }
    }
}

/* ---- screen ---- */

static unsigned char canvas[LCD_H][LCD_W][3];   /* blue, green, red */
static unsigned char *fb;
static int fb_pitch, fb_bytes;

static int open_screen(void)
{
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    unsigned long start, size;
    int fd = open(FB_DEVICE, O_RDWR);
    void *map;

    if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &var))
        return -1;
    if (var.bits_per_pixel != 24)
    {
        /* what Rockbox does as well; if it fails the current format is used */
        var.bits_per_pixel = 24;
        ioctl(fd, FBIOPUT_VSCREENINFO, &var);
        if (ioctl(fd, FBIOGET_VSCREENINFO, &var))
            return -1;
    }
    if (ioctl(fd, FBIOGET_FSCREENINFO, &fix))
        return -1;

    fb_bytes = var.bits_per_pixel / 8;
    fb_pitch = fix.line_length;
    if (var.xres < LCD_W || var.yres < LCD_H || fb_bytes < 2 || fb_bytes > 4 ||
        fb_pitch < LCD_W * fb_bytes || fb_pitch > 16384 || var.yoffset > 4096)
        return -1;

    start = (unsigned long)var.yoffset * fb_pitch;
    size = start + (unsigned long)LCD_H * fb_pitch;
    if (size > fix.smem_len)
        return -1;
    map = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED)
        return -1;

    fb = (unsigned char *)map + start;
    ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK);
    return 0;
}

static void show(void)
{
    for (int y = 0; y < LCD_H; y++)
    {
        const unsigned char *src = canvas[y][0];
        unsigned char *dst = fb + y * fb_pitch;

        if (fb_bytes == 3)
        {
            memcpy(dst, src, LCD_W * 3);
            continue;
        }
        for (int x = 0; x < LCD_W; x++, src += 3, dst += fb_bytes)
        {
            if (fb_bytes == 2)
            {
                unsigned v = src[2] >> 3 << 11 | src[1] >> 2 << 5 | src[0] >> 3;
                dst[0] = v;
                dst[1] = v >> 8;
            }
            else
            {
                memcpy(dst, src, 3);
                dst[3] = 0;
            }
        }
    }
}

static void clear_screen(void)
{
    if (fb)
        memset(fb, 0, LCD_H * fb_pitch);
}

static int backlight_on(void)
{
    int fd = open(BACKLIGHT, O_WRONLY);
    int ok = fd >= 0 && write(fd, BRIGHTNESS, 1) == 1;

    if (fd >= 0)
        close(fd);
    return ok ? 0 : -1;
}

/* ---- drawing ---- */

/* alpha 0-15 */
static void blend(int x, int y, unsigned rgb, int alpha)
{
    if (x < 0 || x >= LCD_W || y < 0 || y >= LCD_H)
        return;
    for (int i = 0; i < 3; i++, rgb >>= 8)
    {
        int c = canvas[y][x][i];
        canvas[y][x][i] = c + ((int)(rgb & 0xff) - c) * alpha / 15;
    }
}

static void fill(int x, int y, int w, int h, unsigned rgb)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            blend(i, j, rgb, 15);
}

static int char_width(const struct font *f, char c)
{
    return c >= 32 && c < 127 ? f->width[c - 32] : 0;
}

static int text_width(const struct font *f, const char *s)
{
    int w = 0;

    while (*s)
        w += char_width(f, *s++);
    return w;
}

/* Cut off with .. if it's wider than max */
static void text(const struct font *f, int x, int y, int max, unsigned rgb,
                 const char *s)
{
    int dot = char_width(f, '.');
    int limit = text_width(f, s) > max ? x + max - 2 * dot : x + max;

    for (; *s; s++)
    {
        int w = char_width(f, *s);
        const unsigned char *a;

        if (x + w > limit)
        {
            if (limit < x + max)
                s = "..", limit = x + max, w = dot;
            else
                return;
        }
        if (!w)
            continue;
        a = f->alpha + f->offset[*s - 32];
        for (int j = 0; j < f->height; j++)
            for (int i = 0; i < w; i++)
                blend(x + i, y + j, rgb, *a++);
        x += w;
    }
}

/* Glossy bar: a light upper half, a darker lower half that gets lighter */
static void selection_bar(int x, int y, int w, int h)
{
    for (int j = 0; j < h; j++)
    {
        int half = h / 2, inset = j == 0 || j == h - 1 ? 2 : j == 1 || j == h - 2;
        int a = j < half ? 15 - j * 5 / half : 1 + (j - half) * 6 / half;

        for (int i = x + inset; i < x + w - inset; i++)
        {
            blend(i, y + j, 0x2aa396, 15);
            blend(i, y + j, 0xb4fff3, a);
        }
    }
}

static void draw(int selected, int seconds)
{
    int pitch = entries > LIST_H / 27 ? LIST_H / MAX_ENTRIES : 27;
    const struct font *f = &font_small;
    char number[16];
    int w;

    for (int y = 0; y < LCD_H; y++)
        for (int x = 0; x < LCD_W; x++)
            memcpy(canvas[y][x], bg_palette[bg_pixels[y * LCD_W + x]], 3);

    text(&font_big, 8, 30, 131, 0xe6fffb, "COPLAND OS");
    text(f, 8, 32 + font_big.height, 131, 0x9ad4cb, "select system");

    for (int i = 0; i < entries; i++)
    {
        int y = LIST_Y + i * pitch;

        if (i == selected)
            selection_bar(LIST_X, y, LIST_W, pitch - 1);
        text(f, LIST_X + 12, y + (pitch - f->height) / 2, LIST_W - 24,
             i == selected ? 0x04211f : 0xc8efe9, entry[i].name);
    }

    text(f, 14, 270, 180, 0x9ad4cb, "Up / Down: move");
    text(f, 14, 288, 180, 0x9ad4cb, "Centre: start");
    snprintf(number, sizeof number, "%d s", seconds);
    w = text_width(f, number);
    text(f, 226 - w, 288, w, 0xe6fffb, number);
    fill(14, 309, 212, 2, 0x12302e);
    fill(14, 309, 212 * seconds / (TIMEOUT_MS / 1000), 2, 0x5fe8d8);
}

/* ---- */

static int save_choice(const char *path, char *action)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int len = strlen(action), ok;

    if (fd < 0)
        return -1;
    action[len++] = '\n';
    ok = write(fd, action, len) == len;
    return close(fd) || !ok ? -1 : 0;
}

/* Returns the chosen entry, -1 if there's no choice, -2 for an error */
static int run_menu(void)
{
    long start = now_ms(), last = start;
    int selected = 0, shown = -1;

    while (1)
    {
        long now = now_ms();
        int seconds, key;

        if (now - last >= TIMEOUT_MS || now - start >= TOTAL_MS)
            return -1;

        seconds = (TIMEOUT_MS - (now - last) + 999) / 1000;
        if (seconds != shown)
        {
            draw(selected, seconds);
            show();
            if (shown < 0 && backlight_on())
                return -2;
            shown = seconds;
        }

        key = read_keys();
        if (key < 0)
            return -2;
        if (key == KEY_CENTRE)
            return selected;
        if (key < KEY_COUNT)
        {
            selected += key == KEY_UP ? entries - 1 : 1;
            selected %= entries;
            last = now_ms();
            alarm(ALARM_S);
            shown = 0;  /* draw again */
        }
        usleep(POLL_MS * 1000);
    }
}

static void on_alarm(int sig)
{
    (void)sig;
    clear_screen();
    _exit(EXIT_FAILED);
}

/* Let go of the buttons first, or Rockbox takes the press as its own. A stuck
 * button only costs 2 s. */
static void wait_release(void)
{
    int i, k, up = 0;

    for (i = 0; i < 100 && up < 3; i++) {
        up++;
        for (k = 0; k < KEY_COUNT; k++)
            if (pressed(key_pin[k]) > 0)
                up = 0;
        if (pressed(PIN_USER) > 0)
            up = 0;
        usleep(20000);
    }
}

int main(int argc, char **argv)
{
    sigset_t set;
    int choice, held;

    signal(SIGALRM, on_alarm);
    sigemptyset(&set);
    sigaddset(&set, SIGALRM);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    alarm(ALARM_S);

    /* "now" as third argument: a second menu, the button isn't held */
    if (argc != 3 && (argc != 4 || strcmp(argv[3], "now")))
        return EXIT_FAILED;
    gpio_fd = open(GPIO_DEVICE, O_RDONLY);
    if (gpio_fd < 0)
        return EXIT_FAILED;
    held = argc == 4 ? 1 : pressed_twice(PIN_USER);
    if (held <= 0)
        return held ? EXIT_FAILED : EXIT_NOTHING;

    load_menu(argv[1]);
    if (!entries || open_screen())
        return EXIT_FAILED;

    choice = run_menu();
    clear_screen();
    wait_release();
    if (choice == -1)
        return EXIT_NOTHING;
    if (choice < 0 || save_choice(argv[2], entry[choice].action))
        return EXIT_FAILED;
    return EXIT_CHOSEN;
}
