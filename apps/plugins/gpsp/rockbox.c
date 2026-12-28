/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Rockbox front-end for gpSP, a Game Boy Advance emulator.
 * It drives the unmodified libretro interface of the core.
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
#include "plugin.h"
#include "lib/helper.h"
#include "lib/pluginlib_exit.h"
#include "core/libretro/libretro-common/include/libretro.h"
#include "sideways.h"

#define GBA_W       240
#define GBA_H       160
#define SCREEN_Y    ((LCD_HEIGHT - GBA_H) / 4)
#define DATA_DIR    PLUGIN_GAMES_DATA_DIR "/gpsp"
#define CORE_RATE   32768
#define OUT_RATE    44100
#define RING        8192            /* output frames, power of two */
#define CHUNK       1024            /* frames per mixer callback */
#define TARGET      (RING / 2)      /* emulation is held back above this */

struct config
{
    int version, swap_ab, frameskip, sound, show_fps, user_button;
    int sideways;       /* added later: an older settings file ends before it */
};
#define CFG_OLD_SIZE offsetof(struct config, sideways)
static struct config cfg;
static const struct config defaults = { 2, 0, 1, 1, 0, 0, 0 };
static char fps_text[32];

static char name[MAX_PATH], path[MAX_PATH];
static bool options_changed, want_menu, quit;
static const char *parameter_path;
static fb_data *lcd_fb;
static unsigned frames_shown, frames_run, fps_shown, fps_run;
static long fps_tick;

/** memory **/
static unsigned char *pool;
static size_t pool_size;

void *gpsp_rom_block(unsigned index, size_t size)
{
    return (index + 1) * size <= pool_size ? pool + index * size : NULL;
}

/** files: the parts of libretro-common's file_stream the core uses **/
typedef struct RFILE RFILE;
RFILE *filestream_open(const char *file, unsigned mode, unsigned hints)
{
    int fd = rb->open(file, O_RDONLY);
    (void)mode; (void)hints;
    return fd < 0 ? NULL : (RFILE *)(intptr_t)(fd + 1);
}
#define FD(f) ((int)(intptr_t)(f) - 1)
int64_t filestream_seek(RFILE *f, int64_t offset, int whence)
{
    return rb->lseek(FD(f), (off_t)offset, whence) < 0 ? -1 : 0;
}
int64_t filestream_read(RFILE *f, void *data, int64_t len)
{
    size_t done = 0;
    while (done < (size_t)len)
    {
        ssize_t n = rb->read(FD(f), (char *)data + done, (size_t)len - done);
        if (n <= 0)
            break;
        done += n;
    }
    return done;
}
int64_t filestream_get_size(RFILE *f) { return rb->ffilesize(FD(f)); }
int filestream_close(RFILE *f) { return rb->close(FD(f)); }
void filestream_vfs_init(const struct retro_vfs_interface_info *i) { (void)i; }

/** sound: 32768 Hz from the core, interpolated to 44100 Hz in a ring **/
static int16_t ring[RING][2], silence[CHUNK][2];
static volatile unsigned ring_rd, ring_wr, pending;
static uint32_t phase;
static int last_l, last_r;
static retro_audio_buffer_status_callback_t status_cb;

static inline unsigned ring_fill(void) { return ring_wr - ring_rd; }

static void get_more(const void **start, size_t *size)
{
    ring_rd += pending;
    unsigned at = ring_rd % RING;
    if (ring_fill() >= CHUNK)
    {
        pending = MIN(CHUNK, RING - at);
        *start = ring[at];
        *size = pending * 4;
    }
    else
    {
        pending = 0;
        *start = silence;
        *size = sizeof(silence);
    }
}

static size_t audio_batch(const int16_t *in, size_t frames)
{
    const uint32_t step = ((uint64_t)CORE_RATE << 16) / OUT_RATE;
    for (size_t i = 0; i < frames; i++, in += 2)
    {
        int l = cfg.sound ? in[0] : 0, r = cfg.sound ? in[1] : 0;
        for (; phase < 0x10000; phase += step)
        {
            if (ring_fill() >= RING - 1)
                continue;
            int16_t *o = ring[ring_wr % RING];
            int f = phase >> 2;         /* 14 bit, so the product fits */
            o[0] = last_l + (((l - last_l) * f) >> 14);
            o[1] = last_r + (((r - last_r) * f) >> 14);
            asm volatile ("" ::: "memory");
            ring_wr++;
        }
        phase -= 0x10000;
        last_l = l;
        last_r = r;
    }
    return frames;
}

static void sound_start(void)
{
    static const struct mixer_play_cbs cbs = { .get_more = get_more };
    ring_rd = ring_wr = pending = 0;
    rb->audio_stop();
#if INPUT_SRC_CAPS != 0
    rb->audio_set_input_source(AUDIO_SRC_PLAYBACK, SRCF_PLAYBACK);
    rb->audio_set_output_source(AUDIO_SRC_PLAYBACK);
#endif
    rb->mixer_set_frequency(OUT_RATE);
    rb->pcmbuf_fade(false, true);
    rb->mixer_channel_play_data(PCM_MIXER_CHAN_PLAYBACK, &cbs, NULL, 0);
}

static void sound_stop(void)
{
    rb->pcmbuf_fade(false, false);
    rb->mixer_channel_stop(PCM_MIXER_CHAN_PLAYBACK);
    rb->mixer_set_frequency(HW_SAMPR_DEFAULT);
}

/** picture **/
#ifdef HAVE_LCD_SCANOUT
/* 24 bit colour of the low byte and of the high byte of a pixel */
static uint32_t rgb_table[512];

static void make_table(void)
{
    for (unsigned i = 0; i < 256; i++)
    {
        unsigned b = i & 31, g = i >> 5, r = i >> 3, h = i & 7;
        rgb_table[i] = (b << 3 | b >> 2) | g << 10;
        rgb_table[i + 256] = (h << 5 | h >> 1) << 8 | (r << 3 | r >> 2) << 16;
    }
}
#endif

/* "Screen: sideways": the picture fills the panel. With "Show speed" panel rows
 * 8 to 15 are not drawn by the picture: the speed text (black strip) stays there. */
static void sideways_refresh(const void *data, size_t pitch)
{
    const int low = !(cfg.sideways & 1), right = cfg.sideways > 2;
    const ptrdiff_t step = right ? -(ptrdiff_t)pitch : (ptrdiff_t)pitch;
    if (right)
        data = (const char *)data + (GBA_H - 1) * pitch;    /* last line first */
#ifdef HAVE_LCD_SCANOUT
    char *out = rb->lcd_get_scanout();
    if (out)
    {
        static uint32_t line[SW_W * 3 / 4];
        unsigned last = GBA_W;
        for (unsigned py = 0; py < SW_H; py++, out += LCD_WIDTH * 3)
        {
            unsigned x = sw_src_x(right ? SW_H - 1 - py : py, low);
            if (cfg.show_fps && py >= 8 && py < 16)
                continue;               /* keep the speed text's rows */
            if (x != last)
                sw_row24(line, (const char *)data + x * 2, step, rgb_table);
            last = x;
            rb->memcpy(out, line, sizeof(line));
        }
        return;
    }
#endif
    for (unsigned py = 0; py < SW_H; py++)
    {
        const char *col = (const char *)data +
                          sw_src_x(right ? SW_H - 1 - py : py, low) * 2;
        fb_data *d = lcd_fb + py * LCD_WIDTH;
        for (unsigned px = 0; px < SW_W; px++)
        {
            unsigned p = *(const uint16_t *)(col + (ptrdiff_t)sw_src_y(px) * step);
            unsigned r = p >> 11, g = (p >> 5) & 63, b = p & 31;
            *d++ = FB_RGBPACK((r << 3) | (r >> 2), (g << 2) | (g >> 4),
                              (b << 3) | (b >> 2));
        }
    }
    if (cfg.show_fps)
        rb->lcd_putsxy(8, 8, fps_text);
    rb->lcd_update();
}

static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
    frames_run++;
    if (!data)
        return;             /* skipped frame */
    frames_shown++;
    if (cfg.sideways && w == GBA_W && h == GBA_H)
    {
        sideways_refresh(data, pitch);
        return;
    }
#ifdef HAVE_LCD_SCANOUT
    /* Straight to the screen: Rockbox's framebuffer would be written and read
     * again for nothing. It keeps the text around the picture. */
    char *out = rb->lcd_get_scanout();
    if (out)
    {
        extern void gpsp_blit(void *dst, const void *src, const uint32_t *table);
        out += (SCREEN_Y * LCD_WIDTH + (LCD_WIDTH - GBA_W) / 2) * 3;
        for (unsigned y = 0; y < h; y++, out += LCD_WIDTH * 3)
            gpsp_blit(out, (const char *)data + y * pitch, rgb_table);
        return;
    }
#endif
    for (unsigned y = 0; y < h; y++)
    {
        const uint16_t *s = (const uint16_t *)((const char *)data + y * pitch);
        fb_data *d = lcd_fb + (SCREEN_Y + y) * LCD_WIDTH + (LCD_WIDTH - GBA_W) / 2;
        for (unsigned x = 0; x < w; x++)
        {
            unsigned p = *s++, r = p >> 11, g = (p >> 5) & 63, b = p & 31;
            *d++ = FB_RGBPACK((r << 3) | (r >> 2), (g << 2) | (g >> 4),
                              (b << 3) | (b >> 2));
        }
    }
    rb->lcd_update_rect((LCD_WIDTH - GBA_W) / 2, SCREEN_Y, GBA_W, GBA_H);
}

/** buttons
 * d-pad = d-pad, centre = Start, Menu = A, Back = B, Power = this menu.
 * User is a shift key: + Menu = R, + Back = L, + centre = Select, or it can
 * be set to be L or R itself. **/
static unsigned pad;

static void input_poll(void)
{
    int b = rb->button_status(), ev;
    bool shift = (b & BUTTON_USER) && cfg.user_button == 0;
    int a = shift ? RETRO_DEVICE_ID_JOYPAD_R : RETRO_DEVICE_ID_JOYPAD_A;
    int c = shift ? RETRO_DEVICE_ID_JOYPAD_L : RETRO_DEVICE_ID_JOYPAD_B;

    pad = 0;
    if (b & BUTTON_UP)     pad |= 1 << RETRO_DEVICE_ID_JOYPAD_UP;
    if (b & BUTTON_DOWN)   pad |= 1 << RETRO_DEVICE_ID_JOYPAD_DOWN;
    if (b & BUTTON_LEFT)   pad |= 1 << RETRO_DEVICE_ID_JOYPAD_LEFT;
    if (b & BUTTON_RIGHT)  pad |= 1 << RETRO_DEVICE_ID_JOYPAD_RIGHT;
    if (b & BUTTON_SELECT) pad |= 1 << (shift ? RETRO_DEVICE_ID_JOYPAD_SELECT
                                              : RETRO_DEVICE_ID_JOYPAD_START);
    if (b & (cfg.swap_ab ? BUTTON_BACK : BUTTON_MENU)) pad |= 1 << a;
    if (b & (cfg.swap_ab ? BUTTON_MENU : BUTTON_BACK)) pad |= 1 << c;
    if ((b & BUTTON_USER) && cfg.user_button)
        pad |= 1 << (cfg.user_button == 1 ? RETRO_DEVICE_ID_JOYPAD_L
                                          : RETRO_DEVICE_ID_JOYPAD_R);
    if (cfg.sideways)
        pad = sw_pad(pad, cfg.sideways > 2);      /* only here: the plugin's menus keep their buttons */

    while ((ev = rb->button_get(false)) != BUTTON_NONE)
    {
        if (ev == (BUTTON_POWER | BUTTON_REL))
            want_menu = true;
        else if (ev & SYS_EVENT)
            exit_on_usb(ev);        /* runs the exit handler if needed */
    }
}

static int16_t input_state(unsigned port, unsigned dev, unsigned index, unsigned id)
{
    (void)dev; (void)index;
    if (port)
        return 0;
    return id == RETRO_DEVICE_ID_JOYPAD_MASK ? (int16_t)pad : (int16_t)((pad >> id) & 1);
}

/** core settings **/
static const char *option(const char *key)
{
    static const struct { const char *key, *value; } fixed[] = {
        { "gpsp_drc", "enabled" }, { "gpsp_bios", "auto" },
        { "gpsp_boot_mode", "game" }, { "gpsp_sound_rate", "32768" },
        { "gpsp_rtc_time_source", "system" }, { "gpsp_serial", "disabled" },
        { "gpsp_frameskip_interval", "1" },
    };
    if (!rb->strcmp(key, "gpsp_frameskip"))
        return cfg.frameskip == 0 ? "disabled" :
               cfg.frameskip == 1 ? "auto" : "fixed_interval";
    for (unsigned i = 0; i < ARRAYLEN(fixed); i++)
        if (!rb->strcmp(key, fixed[i].key))
            return fixed[i].value;
    return NULL;
}

static bool environment(unsigned cmd, void *data)
{
    switch (cmd)
    {
    case RETRO_ENVIRONMENT_GET_VARIABLE:
    {
        struct retro_variable *v = data;
        return (v->value = option(v->key)) != NULL;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        *(bool *)data = options_changed;
        options_changed = false;
        return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *(const char **)data = DATA_DIR;
        return true;
    case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK:
        status_cb = data ? ((struct retro_audio_buffer_status_callback *)data)->callback
                         : NULL;
        return true;
    case RETRO_ENVIRONMENT_SET_MESSAGE:
        rb->splash(HZ, ((const struct retro_message *)data)->msg);
        return true;
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
    case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:
        return true;
    }
    return false;
}

/** saves **/
static uint32_t saved_crc, seen_crc;
static bool loaded;
/* sram_locked: the save file exists but cannot be used whole: never written
 * over. The automatic place (<name>.auto) goes only with the cartridge save
 * and the ROM it was made with; the owner's .state is written by Save only. */
struct place
{
    char magic[4];              /* "YPGA" */
    uint32_t sav_crc, rom_crc, rom_size;
};
static struct place place_want;
static bool sram_locked, state_dirty, save_warned, auto_loaded;
/* bytes after the 128 KB of a cartridge save (clock data of some emulators) */
static unsigned char sram_tail[64];
static size_t sram_tail_len;
int gpsp_crashed;               /* set by native.c: nothing is saved then */

static uint32_t sram_crc(void)
{
    return rb->crc_32(retro_get_memory_data(RETRO_MEMORY_SAVE_RAM),
                      retro_get_memory_size(RETRO_MEMORY_SAVE_RAM), 0xffffffff);
}

/* write to a new file first, so a flat battery cannot ruin the old save */
static bool write_file2(const char *ext, const void *data, size_t size,
                       const void *tail, size_t tail_size)
{
    char tmp[MAX_PATH];
    rb->snprintf(tmp, sizeof(tmp), DATA_DIR "/%s.tmp", name);
    rb->snprintf(path, sizeof(path), DATA_DIR "/%s.%s", name, ext);
    int fd = rb->open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return false;
    bool ok = rb->write(fd, data, size) == (ssize_t)size;
    if (ok && tail_size)
        ok = rb->write(fd, tail, tail_size) == (ssize_t)tail_size;
    ok = rb->close(fd) == 0 && ok;
    if (ok && rb->rename(tmp, path) == 0)
        return true;
    rb->remove(tmp);
    return false;
}

static bool write_file(const char *ext, const void *data, size_t size)
{
    return write_file2(ext, data, size, NULL, 0);
}

static bool read_file(const char *ext, void *data, size_t size, bool exact)
{
    rb->snprintf(path, sizeof(path), DATA_DIR "/%s.%s", name, ext);
    int fd = rb->open(path, O_RDONLY);
    if (fd < 0)
        return false;
    ssize_t n = rb->read(fd, data, size);
    rb->close(fd);
    return exact ? n == (ssize_t)size : n > 0;
}

/* the cartridge save: a smaller save is filled the way a new cartridge has
 * it; only a file that is damaged, or cannot be read, is not written over */
static bool valid_sram_size(long n)
{
    return n == 512 || n == 8192 || n == 32768 || n == 65536 || n == 131072 ||
           (n > 131072 && n <= 131072 + (long)sizeof(sram_tail));
}

static void sram_load(void)
{
    void *data = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    size_t size = retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    int fd;

    sram_locked = false;
    if (!size)
        return;
    rb->snprintf(path, sizeof(path), DATA_DIR "/%s.sav", name);
    fd = rb->open(path, O_RDONLY);
    if (fd < 0)
    {
        sram_locked = rb->file_exists(path);
        if (!sram_locked)
            rb->memset(data, 0xff, size);
        return;
    }
    long fsize = rb->ffilesize(fd);
    size_t want = fsize < (long)size ? (size_t)fsize : size;
    ssize_t n = rb->read(fd, data, want);
    sram_tail_len = 0;
    if (n == (ssize_t)want && fsize > (long)size && fsize - (long)size <= (long)sizeof(sram_tail))
        sram_tail_len = rb->read(fd, sram_tail, fsize - size);
    rb->close(fd);
    sram_locked = n != (ssize_t)want || !valid_sram_size(fsize) ||
                  (fsize > (long)size && (long)sram_tail_len != fsize - (long)size);
    if (!sram_locked && want < size)
        rb->memset((unsigned char *)data + want, 0xff, size - want);
}

static bool sram_save(void)
{
    uint32_t crc = sram_crc();
    if (crc == saved_crc)
        return true;
    if (sram_locked || !write_file2("sav", retro_get_memory_data(RETRO_MEMORY_SAVE_RAM),
                                    retro_get_memory_size(RETRO_MEMORY_SAVE_RAM),
                                    sram_tail, sram_tail_len))
        return false;
    saved_crc = crc;
    return true;
}

/* 1: loaded. 0: there is none. -1: not for this save (core untouched).
 * -2: it could not be loaded (core may be half loaded: start again). */
static int place_read(const char *ext, const struct place *want)
{
    size_t size = retro_serialize_size();
    size_t hs = want ? sizeof(*want) : 0;
    /* the core's own malloc: the audio buffer is full of ROM */
    extern void *malloc(size_t);
    extern void free(void *);
    unsigned char *buf = malloc(hs + size);
    if (!buf)
        return -2;
    rb->snprintf(path, sizeof(path), DATA_DIR "/%s.%s", name, ext);
    int fd = rb->open(path, O_RDONLY);
    if (fd >= 0)
    {
        long fsz = rb->ffilesize(fd);
        rb->close(fd);
        if (fsz != (long)(hs + size))  /* damaged or from another size: core untouched */
        {
            free(buf);
            return -1;
        }
    }
    bool ok = read_file(ext, buf, hs + size, true);
    bool exists = rb->file_exists(path);
    if (ok && want)
    {
        struct place h;
        rb->memcpy(&h, buf, hs);
        ok = h.magic[0] == 'Y' && h.magic[1] == 'P' && h.magic[2] == 'G' &&
             h.magic[3] == 'A' && h.sav_crc == want->sav_crc &&
             h.rom_crc == want->rom_crc && h.rom_size == want->rom_size;
        if (!ok)
        {
            free(buf);
            return exists ? -1 : 0;
        }
    }
    if (ok)
        ok = retro_unserialize(buf + hs, size);
    free(buf);
    return ok ? 1 : exists ? -2 : 0;
}

/* writes the place (with its header) or, with want NULL, the manual state */
static bool place_write(const char *ext, const struct place *p)
{
    size_t size = retro_serialize_size();
    size_t hs = p ? sizeof(*p) : 0;
    extern void *malloc(size_t);
    extern void free(void *);
    unsigned char *buf = malloc(hs + size);
    bool ok = buf != NULL;
    if (ok)
    {
        rb->memset(buf, 0, hs + size);
        if (p)
            rb->memcpy(buf, p, hs);
        ok = retro_serialize(buf + hs, size) && write_file(ext, buf, hs + size);
    }
    free(buf);
    return ok;
}

static void state_io(bool save)
{
    if (save)
    {
        bool ok = sram_save() && place_write("state", NULL);
        rb->splash(HZ, ok ? "Game saved" : "Could not save the game");
        return;
    }
    int r = place_read("state", NULL);
    if (r > 0)
    {
        rb->splash(HZ, "Game loaded");
    }
    else if (r == 0)
        rb->splash(HZ, "No saved game");
    else if (r == -1)
        rb->splash(HZ * 3, "The saved game could not be read");
    else
    {
        retro_reset();      /* a half-read place can leave the core broken */
        state_dirty = true;
        rb->splash(HZ * 3, "Saved game could not be read: started again");
    }
}

/* the ROM that a place goes with: its header and its size */
static void rom_id(const char *file)
{
    unsigned char head[0x150];
    int fd = rb->open(file, O_RDONLY);
    rb->memcpy(place_want.magic, "YPGA", 4);
    place_want.rom_crc = place_want.rom_size = 0;
    if (fd < 0)
        return;
    place_want.rom_size = (uint32_t)rb->ffilesize(fd);
    if (rb->read(fd, head, sizeof(head)) == (ssize_t)sizeof(head))
        place_want.rom_crc = rb->crc_32(head, sizeof(head), 0xffffffff);
    rb->close(fd);
}

/** menu **/
static void draw_screen(void)
{
    struct viewport *vp = *(rb->screens[SCREEN_MAIN]->current_viewport);
    rb->lcd_set_backdrop(NULL);
    rb->lcd_set_foreground(LCD_WHITE);
    rb->lcd_set_background(LCD_BLACK);
    rb->lcd_clear_display();
    rb->lcd_setfont(FONT_SYSFIXED);
    lcd_fb = vp->buffer->fb_ptr;
    if (cfg.sideways)       /* the picture fills the panel: black, no help text */
    {
        rb->lcd_update();
        return;
    }
    int y = SCREEN_Y + GBA_H + 24;
    static const char * const help[2][4] = {
        { "Menu   A       Back   B", "Centre Start   Power  options",
          "User + Menu    R", "User + Back    L" },
        { "Menu   B       Back   A", "Centre Start   Power  options",
          "User + Back    R", "User + Menu    L" } };
    for (int i = 0; i < 4; i++)
        if (i < 2 || cfg.user_button == 0)
            rb->lcd_putsxy(8, y + i * 12, help[cfg.swap_ab][i]);
    rb->lcd_putsxy(8, y + 48, cfg.user_button == 0 ? "User + Centre  Select" :
                              cfg.user_button == 1 ? "User   L" : "User   R");
    rb->lcd_update();
}

/* the rarely changed things: each line shows its current value */
static void settings_menu(void)
{
    static const struct opt_items user[] = {
        { "Shift (L, R, Select)", -1 }, { "L", -1 }, { "R", -1 } };
    static const struct opt_items skip[] = {
        { "Off", -1 }, { "Automatic", -1 }, { "Every other frame", -1 } };
    static const char * const user_name[] = { "Shift", "L", "R" };
    static const char * const skip_name[] = { "Off", "Automatic", "Every other" };
    static const char * const on_off[] = { "Off", "On" };
    static const char * const screen_name[] = { "upright",
        "sideways left", "sideways left, low",      /* hand on the d-pad */
        "sideways right", "sideways right, low" };
    char lab[6][32];
    int sel = 0;
    MENUITEM_STRINGLIST(menu, "Settings", NULL, "User button", "Swap A and B",
                        "Sound", "Frame skipping", "Show speed", "Screen");
    for (bool done = false; !done; )
    {
        rb->snprintf(lab[0], sizeof(lab[0]), "User button: %s", user_name[cfg.user_button]);
        rb->snprintf(lab[1], sizeof(lab[1]), "Swap A and B: %s", on_off[cfg.swap_ab]);
        rb->snprintf(lab[2], sizeof(lab[2]), "Sound: %s", on_off[cfg.sound]);
        rb->snprintf(lab[3], sizeof(lab[3]), "Frame skipping: %s", skip_name[cfg.frameskip]);
        rb->snprintf(lab[4], sizeof(lab[4]), "Show speed: %s", on_off[cfg.show_fps]);
        rb->snprintf(lab[5], sizeof(lab[5]), "Screen: %s", screen_name[cfg.sideways]);
        for (int i = 0; i < 6; i++)
            menu_[i] = lab[i];
        done = true;
        switch (rb->do_menu(&menu, &sel, NULL, false))
        {
        case 0: rb->set_option("User button", &cfg.user_button, RB_INT, user, 3, NULL);
                done = false; break;
        case 1: cfg.swap_ab = !cfg.swap_ab; done = false; break;
        case 2: cfg.sound = !cfg.sound; done = false; break;
        case 3: rb->set_option("Frame skipping", &cfg.frameskip, RB_INT, skip, 3, NULL);
                done = false; break;
        case 4: cfg.show_fps = !cfg.show_fps; done = false; break;
        case 5: cfg.sideways = (cfg.sideways + 1) % 5; done = false; break;
        case MENU_ATTACHED_USB: exit(PLUGIN_USB_CONNECTED);
        }
    }
}

static void options_menu(void)
{
    int sel = 0;
    MENUITEM_STRINGLIST(menu, "gpSP", NULL, "Resume", "Save", "Load",
                        "Settings", "Restart", "Quit");
    sound_stop();
    if (!sram_save())
        rb->splash(HZ * 2, "Could not write the save file");
    else if (state_dirty && !sram_locked)   /* before the menu: a power off in it loses nothing */
    {
        place_want.sav_crc = sram_crc();
        place_write("auto", &place_want);
    }
    backlight_use_settings();
    rb->button_clear_queue();
    for (bool done = false; !done; )
    {
        done = true;
        switch (rb->do_menu(&menu, &sel, NULL, false))
        {
        case 1: state_io(true); done = false; break;
        case 2: state_io(false); done = false; break;
        case 3: settings_menu(); done = false; break;
        case 4: if (rb->yesno_pop("Start the game again?"))
                {
                    retro_reset();
                    state_dirty = true;
                }
                else done = false;
                break;
        case 5: quit = true; break;
        case MENU_ATTACHED_USB: exit(PLUGIN_USB_CONNECTED);
        }
    }
    options_changed = true;
    int fd = rb->open(DATA_DIR "/gpsp.cfg", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0)
    {
        rb->write(fd, &cfg, sizeof(cfg));
        rb->close(fd);
    }
    if (quit)
        return;
    backlight_ignore_timeout();
    draw_screen();
    while (rb->button_status())     /* do not leak the last press */
        rb->sleep(1);
    rb->button_clear_queue();
    fps_tick = *rb->current_tick;
    frames_run = frames_shown = 0;
    sound_start();
}

static void cleanup(void)
{
    sound_stop();
    if (loaded)
    {
        loaded = false;
        if (gpsp_crashed)
        {
            /* a crashed game is neither saved nor continued; a place that was
             * loaded in this session is removed, so the next start is clean */
            if (auto_loaded)
            {
                rb->snprintf(path, sizeof(path), DATA_DIR "/%s.auto", name);
                rb->remove(path);
            }
        }
        else
        {
            /* Quit, Power off, sleep and USB all come here: the save first,
             * then the place that goes with it */
            if (sram_save() && state_dirty && !sram_locked)
            {
                place_want.sav_crc = sram_crc();
                place_write("auto", &place_want);
            }
        }
        retro_unload_game();
        retro_deinit();
    }
    backlight_use_settings();
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    rb->cpu_boost(false);
#endif
}

enum plugin_status plugin_start(const void *parameter)
{
    if (!parameter)
    {
        rb->splash(HZ * 3, "Open a .gba file to play it");
        return PLUGIN_OK;
    }

    parameter_path = parameter;
    const char *base = rb->strrchr(parameter, '/');
    rb->strlcpy(name, base ? base + 1 : parameter, sizeof(name) - 8);
    char *dot = rb->strrchr(name, '.');
    if (dot)
        *dot = 0;
    if (!rb->dir_exists(DATA_DIR))
        rb->mkdir(DATA_DIR);

    cfg = defaults;
    int fd = rb->open(DATA_DIR "/gpsp.cfg", O_RDONLY);
    if (fd >= 0)
    {
        /* a file from before "Screen" is shorter: its other values stay */
        struct config c = defaults;
        ssize_t n = rb->read(fd, &c, sizeof(c));
        if ((n == sizeof(c) || n == (ssize_t)CFG_OLD_SIZE) && c.version == defaults.version &&
            c.user_button >= 0 && c.user_button < 3 && (unsigned)c.swap_ab < 2 &&
            (unsigned)c.frameskip < 3)
        {
            if ((unsigned)c.sideways > 4)
                c.sideways = 0;
            cfg = c;
        }
        rb->close(fd);
    }

    rb->splash(0, "Loading...");
    pool = rb->plugin_get_audio_buffer(&pool_size);     /* stops the music */
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    rb->cpu_boost(true);
#endif
    retro_set_environment(environment);
    retro_set_video_refresh(video_refresh);
    retro_set_audio_sample_batch(audio_batch);
    retro_set_input_poll(input_poll);
    retro_set_input_state(input_state);
    retro_init();
    rom_id(parameter);
    struct retro_game_info info = { .path = parameter };
    if (!retro_load_game(&info))
    {
        retro_deinit();
        rb->splash(HZ * 3, "Could not open this game");
        return PLUGIN_ERROR;
    }
    sram_load();
    seen_crc = saved_crc = sram_crc();
    loaded = true;
    rb_atexit(cleanup);
    warn_no_saves();
    if (sram_locked)
        rb->splash(HZ * 3, "The save file could not be read: it will not be written over");
    /* continue where the game was left: only with this save and this ROM */
    place_want.sav_crc = sram_crc();
    int st = place_read("auto", &place_want);
    if (st > 0)
    {
        auto_loaded = true;
        rb->splash(HZ, "Continued where you left off");
    }
    else if (st == -1)
        rb->splash(HZ * 2, "The saved place is for another save: starting from the save");
    else if (st == -2)
    {
        /* the core may be half loaded: start again, and read the save back */
        retro_reset();
        sram_load();
        seen_crc = saved_crc = sram_crc();
        rb->splash(HZ * 3, "The saved place could not be read: starting from the save");
    }
    state_dirty = false;

#ifdef HAVE_LCD_SCANOUT
    make_table();
#endif
    backlight_ignore_timeout();
    draw_screen();
    rb->button_clear_queue();
    sound_start();

    long save_tick = *rb->current_tick;
    fps_tick = save_tick;
    while (!quit)
    {
        if (status_cb)
        {
            unsigned fill = ring_fill();
            status_cb(true, fill * 100 / RING, fill < RING / 4);
        }
        retro_run();
        state_dirty = true;
        rb->yield();        /* a slow game never waits below */

        /* the sound card is the clock; give up waiting if it stalls */
        long limit = *rb->current_tick + HZ / 4;
        while (ring_fill() > TARGET && TIME_BEFORE(*rb->current_tick, limit))
            rb->sleep(1);

        long now = *rb->current_tick;
        if (TIME_AFTER(now, fps_tick + HZ))
        {
            fps_run = frames_run * HZ / (now - fps_tick);
            fps_shown = frames_shown * HZ / (now - fps_tick);
            fps_tick = now;
            frames_run = frames_shown = 0;
            if (cfg.show_fps)
            {
                rb->snprintf(fps_text, sizeof(fps_text), "speed %3u%%  %2u fps ",
                             fps_run * 100 / 60, fps_shown);
                rb->lcd_putsxy(8, 8, fps_text);
                rb->lcd_update_rect(0, 8, LCD_WIDTH, 8);
            }
        }
        /* write the cartridge save once the game has stopped changing it */
        if (TIME_AFTER(now, save_tick + 5 * HZ))
        {
            uint32_t crc = sram_crc();
            if (crc == seen_crc && crc != saved_crc)
            {
                if (sram_save())
                    save_warned = false;
                else if (!save_warned)
                {
                    save_warned = true;     /* once; it is tried again */
                    rb->splash(HZ * 2, "Could not write the save file");
                }
            }
            seen_crc = crc;
            save_tick = now;
        }
        if (want_menu)
        {
            want_menu = false;
            options_menu();
        }
    }
    /* Quit from the menu of a game under /Games: the Games list again. The
     * save is written first; this is not done for USB, sleep, power off or a crash. */
    if (quit && !gpsp_crashed && !rb->strncmp(parameter_path, "/Games/", 7))
    {
        if (sram_save() && state_dirty && !sram_locked)
        {
            place_want.sav_crc = sram_crc();
            place_write("auto", &place_want);
            state_dirty = false;
        }
        if (rb->file_exists(PLUGIN_GAMES_DIR "/games.rock"))
        {
            return rb->plugin_open(PLUGIN_GAMES_DIR "/games.rock", NULL);
        }
    }
    return PLUGIN_OK;       /* cleanup() runs from the exit handler */
}
