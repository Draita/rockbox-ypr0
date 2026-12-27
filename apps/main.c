/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2002 Björn Stenberg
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
#ifdef YPR0N_DEBUG
#include "box_debug.h"
#endif
#include "config.h"
#include "system.h"

#include "version.h"
#include "gcc_extensions.h"
#include "storage.h"
#include "disk.h"
#include "file_internal.h"
#include "lcd.h"
#include "rtc.h"
#include "debug.h"
#include "led.h"
#include "../kernel-internal.h"
#include "button.h"
#include "core_keymap.h"
#include "tree.h"
#include "filetypes.h"
#include "panic.h"
#include "menu.h"
#include "usb.h"
#include "wifi.h"
#include "powermgmt.h"
#include "adc.h"
#include "i2c.h"
#ifndef DEBUG
#include "serial.h"
#endif
#include "audio.h"
#include "settings.h"
#include "backlight.h"
#include "status.h"
#include "debug_menu.h"
#include "font.h"
#include "language.h"
#include "wps.h"
#include "playlist.h"
#include "core_alloc.h"
#include "rolo.h"
#include "screens.h"
#include "usb_screen.h"
#include "power.h"
#include "talk.h"
#include "plugin.h"
#include "misc.h"
#include "dircache.h"
#include "internal_storage.h"
#ifdef HAVE_TAGCACHE
#include "tagcache.h"
#include "tagtree.h"
#endif
#include "lang.h"
#include "string.h"
#include "splash.h"
#include "eeprom_settings.h"
#include "icon.h"
#include "viewport.h"
#include "skin_engine/skin_engine.h"
#include "statusbar-skinned.h"
#include "bootchart.h"
#include "logdiskf.h"
#include "bootdata.h"
#if defined(HAVE_DEVICEDATA)
#include "devicedata.h"
#endif

#if (CONFIG_PLATFORM & PLATFORM_ANDROID)
#include "notification.h"
#endif
#include "shortcuts.h"

#ifdef IPOD_ACCESSORY_PROTOCOL
#include "iap.h"
#endif

#include "audio_thread.h"
#include "playback.h"
#include "tdspeed.h"
#if defined(HAVE_RECORDING) && !defined(SIMULATOR)
#include "pcm_record.h"
#endif

#ifdef BUTTON_REC
    #define SETTINGS_RESET BUTTON_REC
#elif (CONFIG_KEYPAD == GIGABEAT_PAD)
    #define SETTINGS_RESET BUTTON_A
#endif

#if CONFIG_TUNER
#include "radio.h"
#endif
#if CONFIG_STORAGE_HAS(MMC)
#include "ata_mmc.h"
#endif

#ifdef HAVE_REMOTE_LCD
#include "lcd-remote.h"
#endif

#if CONFIG_USBOTG == USBOTG_ISP1362
#include "isp1362.h"
#endif

#if CONFIG_USBOTG == USBOTG_M5636
#include "m5636.h"
#endif

#ifdef HAVE_HARDWARE_CLICK
#include "piezo.h"
#endif

#if (CONFIG_PLATFORM & PLATFORM_NATIVE)
#define MAIN_NORETURN_ATTR NORETURN_ATTR
#else
/* gcc adds an implicit 'return 0;' at the end of main(), causing a warning
 * with noreturn attribute */
#define MAIN_NORETURN_ATTR
#endif

#if (CONFIG_PLATFORM & PLATFORM_HOSTED)
#ifdef HAVE_MULTIVOLUME
#include "pathfuncs.h" /* for init_volume_names */
#endif
#endif

#if (CONFIG_PLATFORM & PLATFORM_SDL)
#ifdef SIMULATOR
#include "sim_tasks.h"
#endif
#include "system-sdl.h"
#define HAVE_ARGV_MAIN
/* Don't use SDL_main on windows -> no more stdio redirection */
#if defined(WIN32)
#undef main
#endif
#endif /* SDL */

// #define AUTOROCK /* define this to check for "autostart.rock" on boot */
/* Alternatively, you can define autostart plugin path and its argument: */
// #define AUTOROCK     VIEWERS_DATA_DIR"/imageviewer.rock"
// #define AUTOROCK_ARG "/jpegs/sample.jpg"

#if defined(SAMSUNG_YPR0) && !defined(SIMULATOR)
/* Note how long each part of the startup takes in /.rockbox/boot_times.txt */
#include <time.h>
#define BOOT_MARKS 16
static struct { const char *name; long ms; } boot_marks[BOOT_MARKS];
static int boot_mark_count;

static void boot_mark(const char *name)
{
    struct timespec ts;
    if (boot_mark_count >= BOOT_MARKS)
        return;
    clock_gettime(CLOCK_MONOTONIC, &ts); /* counts from the start of Linux */
    boot_marks[boot_mark_count].name = name;
    boot_marks[boot_mark_count++].ms = ts.tv_sec*1000 + ts.tv_nsec/1000000;
    /* shows how far a failed start came */
    fprintf(stderr, "started: %s\n", name);
}

static void boot_log_write(void)
{
    long last = 0;
    int fd = open(ROCKBOX_DIR "/boot_times.txt", O_WRONLY|O_CREAT|O_APPEND, 0666);
    if (fd < 0)
        return;
    if (ffilesize(fd) > 16*1024) /* keep the last few dozen starts only */
        ftruncate(fd, 0);
    fdprintf(fd, "-- start, milliseconds\n");
    for (int i = 0; i < boot_mark_count; i++)
    {
        fdprintf(fd, "%6ld  %s\n", boot_marks[i].ms - last, boot_marks[i].name);
        last = boot_marks[i].ms;
    }
    fdprintf(fd, "%6ld  total\n", last);
    close(fd);
}
#define BOOT_MARK(name)  boot_mark(name)
#define BOOT_LOG_WRITE() boot_log_write()
#else
#define BOOT_MARK(name)
#define BOOT_LOG_WRITE()
#endif

static void init(void);
#ifdef YPR0N_BACKGROUND_CHECK
static bool status_save_later, player_name_later;
static void write_player_name(void);
#endif
/* main(), and various functions called by main() and init() may be
 * be INIT_ATTR. These functions must not be called after the final call
 * to root_menu() at the end of main()
 * see definition of INIT_ATTR in config.h */
#ifdef HAVE_ARGV_MAIN
int main(int argc, char *argv[]) INIT_ATTR MAIN_NORETURN_ATTR ;
int main(int argc, char *argv[])
{
    sys_handle_argv(argc, argv);
#else
int main(void) INIT_ATTR MAIN_NORETURN_ATTR;
int main(void)
{
#endif
    CHART(">init");
    init();
    CHART("<init");
    FOR_NB_SCREENS(i)
    {
        screens[i].clear_display();
        screens[i].update();
    }
    list_init();
    tree_init();
#if defined(HAVE_DEVICEDATA) && !defined(BOOTLOADER) /* SIMULATOR */
    verify_device_data();
#endif
    /* Keep the order of this 3
     * Must be done before any code uses the multi-screen API */
#ifdef HAVE_USBSTACK
    /* All threads should be created and public queues registered by now */
    usb_start_monitoring();
#endif

#if !defined(DISABLE_ACTION_REMAP) && defined(CORE_KEYREMAP_FILE)
    if (file_exists(CORE_KEYREMAP_FILE))
    {
        int mapct = core_load_key_remap(CORE_KEYREMAP_FILE);
        if (mapct <= 0)
            splashf(HZ, "key remap failed: %d,  %s", mapct, CORE_KEYREMAP_FILE);
    }
#endif

#if !defined(BOOTLOADER)
    allocate_playback_log();
#ifdef YPR0N_BACKGROUND_CHECK
    if (!file_exists(ROCKBOX_DIR"/playername.txt"))
    {
        if (sdguard_on_nowait())
            write_player_name();
        else
            player_name_later = true;
    }
#else
    if (!file_exists(ROCKBOX_DIR"/playername.txt"))
    {
        int fd = open(ROCKBOX_DIR"/playername.txt", O_CREAT|O_WRONLY|O_TRUNC, 0666);
        if(fd >= 0)
        {
            fdprintf(fd, "%s", MODEL_NAME);
            close(fd);
        }
    }
#endif
#endif

#ifdef AUTOROCK
    {
        const char *file = ""AUTOROCK;
        file = *file
                ? file
                :
#ifdef APPLICATION
                                ROCKBOX_DIR
#else
                                PLUGIN_APPS_DIR
#endif
                                    "/autostart.rock";
        if (file_exists(file)) /* no complaint if it doesn't exist */
        {
            plugin_load(file,
#ifdef AUTOROCK_ARG
                AUTOROCK_ARG
#else
                NULL
#endif
                ); /* start if it does */
        }
    }
#endif /* #ifdef AUTOROCK */

    global_status.last_volume_change = 0;
    validate_start_directory_init();
    /* no calls INIT_ATTR functions after this point anymore!
     * see definition of INIT_ATTR in config.h */
    BOOT_MARK("menus");
    BOOT_LOG_WRITE();
#ifdef YPR0N_BACKGROUND_CHECK
    sdguard_init_done();    /* from here the check reads as fast as it can */
#endif
    CHART(">root_menu");
#ifdef SAMSUNG_YPR0N
    start_menu_next();
#ifdef YPR0N_DEBUG
    box_menu();
#endif
#endif
#ifdef HAVE_NAND_PRESENT
    internal_tell();
#endif
    root_menu();
}

/* The disk isn't ready at boot, rblogo is stored in bin and erased after boot */
int show_logo_boot( void ) INIT_ATTR;
int show_logo_boot( void )
{
    unsigned char version[32];
    int font_h, ver_w;
    snprintf(version, sizeof(version), "Ver. %s", rbversion);
    ver_w = font_getstringsize(version, NULL, &font_h, FONT_SYSFIXED);
    lcd_clear_display();
    lcd_setfont(FONT_SYSFIXED);
#if defined(SANSA_CLIP) || defined(SANSA_CLIPV2) || defined(SANSA_CLIPPLUS)
    /* display the logo in the blue area of the screen (bottom 48 pixels) */
    if (ver_w > LCD_WIDTH)
        lcd_putsxy(0, 0, rbversion);
    else
        lcd_putsxy((LCD_WIDTH/2) - (ver_w/2), 0, version);
    lcd_bmp(&bm_rockboxlogo, (LCD_WIDTH - BMPWIDTH_rockboxlogo) / 2, 16);
#else
    lcd_bmp(&bm_rockboxlogo, (LCD_WIDTH - BMPWIDTH_rockboxlogo) / 2, 10);
    if (ver_w > LCD_WIDTH)
        lcd_putsxy(0, LCD_HEIGHT-font_h, rbversion);
    else
        lcd_putsxy((LCD_WIDTH/2) - (ver_w/2), LCD_HEIGHT-font_h, version);
#endif
    lcd_setfont(FONT_UI);
    lcd_update();
#ifdef HAVE_REMOTE_LCD
    lcd_remote_clear_display();
    lcd_remote_bmp(&bm_remote_rockboxlogo, 0, 10);
    lcd_remote_setfont(FONT_SYSFIXED);
    if (ver_w > LCD_REMOTE_WIDTH)
        lcd_remote_putsxy(0, LCD_REMOTE_HEIGHT-font_h, rbversion);
    else
        lcd_remote_putsxy((LCD_REMOTE_WIDTH/2) - (ver_w/2),
                      LCD_REMOTE_HEIGHT-font_h, version);
    lcd_remote_setfont(FONT_UI);
    lcd_remote_update();
#endif
#ifdef SIMULATOR
    sleep(HZ); /* sim is too fast to see logo */
#endif
    return 0;
}

#ifdef YPR0N_BACKGROUND_CHECK
/* What init() writes if there is anything to write waits for the check of the
 * card: not in init(), then, but when SYS_WRITES_CHECKED comes */
static void write_player_name(void)
{
    int fd = open(ROCKBOX_DIR"/playername.txt", O_CREAT|O_WRONLY|O_TRUNC, 0666);
    if (fd >= 0)
    {
        fdprintf(fd, "%s", MODEL_NAME);
        close(fd);
    }
}
#endif

#ifdef HAVE_DIRCACHE
static int INIT_ATTR init_dircache(bool preinit)
{
    if (preinit)
        dircache_init(MAX(global_status.dircache_size, 0));

    if (!global_settings.dircache)
        return -1;

    int result = -1;

#ifdef HAVE_EEPROM_SETTINGS
    if (firmware_settings.initialized &&
        firmware_settings.disk_clean &&
        preinit)
    {
        result = dircache_load();
        if (result < 0)
            firmware_settings.disk_clean = false;
    }
    else
#endif /* HAVE_EEPROM_SETTINGS */
    if (!preinit)
    {
        result = dircache_enable();
        if (result != 0)
        {
            if (result > 0)
            {
                /* Print "Scanning disk..." to the display. */
                splash(0, str(LANG_SCANNING_DISK));
                dircache_wait();
                backlight_on();
                show_logo_boot();
            }

            struct dircache_info info;
            dircache_get_info(&info);
            global_status.dircache_size = info.size;
#ifdef YPR0N_BACKGROUND_CHECK
            if (!sdguard_on_nowait())
                status_save_later = true;
            else
#endif
            status_save(true);
        }
        /* else don't wait or already enabled by load */
    }

    return result;
}
#endif /* HAVE_DIRCACHE */

#ifdef HAVE_TAGCACHE
static void init_tagcache(void) INIT_ATTR;
static void init_tagcache(void)
{
    bool clear = false;
#if 0
    long talked_tick = 0;
#endif
    tagcache_init();
#ifdef HAVE_GUARDED_WRITES
    /* Looking for files can take long as well */
    clear = tagcache_splash_build(false, false, false);
    if (tagcache_gave_up())
    {
        splash(HZ*5, "Building the music database was cut off twice. "
                     "To try again: Settings, General Settings, Database");
        clear = true;
    }
#else
    clear = tagcache_splash_build(true, false, false);
#endif
    tagtree_init();

    if (clear)
    {
        backlight_on();
        show_logo_boot();
    }
}
#endif /* HAVE_TAGCACHE */

#if (CONFIG_PLATFORM & PLATFORM_HOSTED)

static void init(void)
{
    BOOT_MARK("Linux, until Rockbox starts");
    system_init();
    core_allocator_init();
    kernel_init();
#ifdef HOSTED_USES_STORAGEAPI
    filesystem_init(); /* Rockbox's own file stack, as on native targets */
#endif
#if defined(APPLICATION) && !defined(HOSTED_USES_STORAGEAPI)
    paths_init();
#endif
    enable_irq();
    lcd_init();
    BOOT_MARK("kernel, screen");
#ifdef HAVE_REMOTE_LCD
    lcd_remote_init();
#endif
    FOR_NB_SCREENS(i)
        global_status.font_id[i] = FONT_SYSFIXED;
    font_init();
    show_logo_boot();
    BOOT_MARK("logo");
    button_init();
    powermgmt_init();
    backlight_init();
    unicode_init();
#ifdef HAVE_MULTIVOLUME
    init_volume_names();
#endif
#ifdef SIMULATOR
    sim_tasks_init();
#endif
#if (CONFIG_PLATFORM & PLATFORM_ANDROID)
    notification_init();
#endif
    lang_init(core_language_builtin, language_strings,
              LANG_LAST_INDEX_IN_ARRAY);
#ifdef DEBUG
    debug_init();
#endif
#if CONFIG_TUNER
    radio_init();
#endif
    BOOT_MARK("buttons, battery, radio");
    prng_init();

    /* Keep the order of this 3 (viewportmanager handles statusbars)
     * Must be done before any code uses the multi-screen API */
    gui_syncstatusbar_init(&statusbars);
    gui_sync_skin_init();
    sb_skin_init();
    viewportmanager_init();

    storage_init();
    BOOT_MARK("SD card");
#ifdef HOSTED_USES_STORAGEAPI
    if (disk_mount_all() <= 0)
        panicf("No usable FAT16/FAT32 partition found");
#endif
    pcm_init();
    dsp_init();
    BOOT_MARK("sound");
    settings_reset();
    settings_load();
    settings_apply(true);
    BOOT_MARK("settings, font");
    init_battery_tables();
#ifdef HAVE_DIRCACHE
    init_dircache(true);
    init_dircache(false);
#endif
#ifdef HAVE_TAGCACHE
    init_tagcache();
#endif
    BOOT_MARK("music database");
    tree_mem_init();
    filetype_init();
    playlist_init();
    shortcuts_init();
    audio_init();
    BOOT_MARK("playlist, playback");
    talk_announce_voice_invalid(); /* notify user w/ voice prompt if voice file invalid */
    settings_apply_skins();
    BOOT_MARK("theme");

/* do USB last so prompt (if enabled) can work correctly if USB was inserted with device off,
 * also doesn't hurt that it will display the nice pretty backdrop this way too. */
#ifndef USB_NONE
    usb_init();
    usb_start_monitoring();
#endif
}

#else /* ! (CONFIG_PLATFORM & PLATFORM_HOSTED) */

#include "errno.h"
#ifdef SAMSUNG_YPR0N
#include "ascodec-target.h"
#include "crash-ypr0n.h"
#include "ata_idle_notify.h"
#include "blackbox-ypr0n.h"
#endif

#ifdef HAVE_GUARDED_WRITES
#include "guarded_writes.h"
#include "sd-target.h"

#ifdef YPR0N_IDLE_WFI_SAFE
/* Once the card can be written: at the start, or after the check */
static void save_cpu_pauses(void)
{
    if (!sdguard_on_nowait())
        return;
    bool save = cpu_pauses_to_save();
#ifdef HAVE_NAND_PRESENT
    save |= internal_to_save();
#endif
    if (save)
    {
        settings_save();
        call_storage_idle_notifys(true);    /* not later: now */
    }
    cpu_pauses_file();
}
#endif

static long check_since;        /* on the screen, 0: not there */

void sdguard_progress(void)
{
    static int count;
    static int shown;
#ifdef YPR0N_BACKGROUND_CHECK
    /* The check in its own thread: no feeding, a main thread which hangs
     * must be seen. It yields every time, music and menu go first. */
    if (sdguard_background())
    {
        yield();
        return;
    }
#endif
    wdt_feed();
    int seconds = check_since ? (current_tick - check_since) / HZ : 0;
    if (seconds >= 5 && seconds != shown)
    {
        shown = seconds;
        lcd_putsf(0, 2, "%d seconds", seconds);
        lcd_update();
    }
    if (++count % 16 == 0)
        yield();
}

void sdguard_stopped(void)
{
    /* This can be any thread, the screen belongs to another */
    button_queue_post(SYS_WRITES_OFF, (intptr_t)sdguard_stop_reason());
}

#ifdef YPR0N_USB_HW
bool sdguard_allowed(void)
{
    return file_exists(ROCKBOX_DIR "/allow-writes");
}
#endif

#ifdef YPR0N_FAST_START
/* The radio and the sound chip take 0.6 s to start, nearly all of it waiting.
 * The card can be read meanwhile. Off: the first version with this froze on the
 * player, and it is not known if this had to do with it. */
static void sound_start_thread(void) INIT_ATTR;
static void sound_start_thread(void)
{
    radio_init();
    pcm_init();
}

/* The thread to wait for before anything uses the two, or 0 */
static unsigned int INIT_ATTR sound_start(void)
{
    static uint32_t stack[(DEFAULT_STACK_SIZE + 0x800) / sizeof (uint32_t)];
    unsigned int id = create_thread(sound_start_thread, stack, sizeof (stack), 0,
                                    "sound start"
                                    IF_PRIO(, PRIORITY_USER_INTERFACE)
                                    IF_COP(, CPU));
    if (!id)
        sound_start_thread();
    return id;
}
#endif

#ifdef YPR0N_BACKGROUND_CHECK
/* what didn't work, for who looks into it. After the check: it writes. */
static void write_trouble_file(void)
{
    int fd = -1;
    for (int i = 0; i < SD_WRITE_WAYS; i++)
    {
        char text[60];
        if (!sd_ypr0n_write_trouble(i, text, sizeof(text)))
            continue;
        if (fd < 0)
            fd = open(ROCKBOX_DIR "/sd-write.txt",
                      O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd >= 0)
            fdprintf(fd, "%s\n", text);
    }
    if (fd >= 0)
        close(fd);
}

/* SYS_WRITES_CHECKED, in the main thread: the check is over */
void sdguard_checked(void)
{
    static bool done;

    /* Also asked for after USB, which swallows the event; only once */
    if (done || !sdguard_check_over())
        return;
    done = true;
    sdguard_reclaim();
    crash_log_checked();
    /* Not sdguard_on(): the answer is no for as long as the check is on */
    if (sdguard_on_nowait())
    {
        write_trouble_file();
#ifdef YPR0N_USB_HW
        usb_ypr0n_save_clocks();    /* init() could not wait for the check */
#endif
        playlist_check_done();
        if (status_save_later)
            status_save(true);
        if (player_name_later)
            write_player_name();
        settings_rename_temps();
#ifdef YPR0N_IDLE_WFI_SAFE
        save_cpu_pauses();
#endif
    }
    status_save_later = player_name_later = false;
}
#endif

/* Saving is for those who ask for it, on a card without any errors */
static void INIT_ATTR allow_writes(void)
{
    if (!file_exists(ROCKBOX_DIR "/allow-writes"))
        return;

#ifdef YPR0N_BACKGROUND_CHECK
    /* The memory now, the check in a thread: the menu comes up meanwhile.
     * If it says no, SYS_WRITES_OFF tells why, as at any other time. */
    if (!sdguard_begin())
        sdguard_launch();
    return;
#endif
    lcd_clear_display();
    lcd_puts(0, 1, "Checking the card...");
    lcd_update();

    check_since = current_tick;
    const char *why = sdguard_start();
    check_since = 0;
    if (why == sdguard_slow)
    {
        lcd_clear_display();
        lcd_puts(0, 1, "The SD card answers slowly.");
        lcd_puts(0, 2, "Nothing will be saved.");
        lcd_update();
        sleep(5*HZ);
    }
    else if (why)
    {
        lcd_clear_display();
        lcd_puts(0, 1, "Settings can't be saved:");
        lcd_puts(0, 2, why);
        lcd_puts(0, 4, "Music plays as usual.");
        for (int i = 0, line = 6; i < SD_WRITE_WAYS; i++)
        {
            char text[60];
            if (sd_ypr0n_write_trouble(i, text, sizeof(text)))
                lcd_puts(0, line++, text);
        }
        lcd_update();
        for (int i = 0; i < 20; i++)    /* long enough for a photo */
        {
            sdguard_progress();
            sleep(HZ);
        }
    }
    else if (!fat_guard_started())
        sdguard_stop("the card is not what it seemed");
    else
    {
        /* what didn't work, for who looks into it */
        int fd = -1;
        for (int i = 0; i < SD_WRITE_WAYS; i++)
        {
            char text[60];
            if (!sd_ypr0n_write_trouble(i, text, sizeof(text)))
                continue;
            if (fd < 0)
                fd = open(ROCKBOX_DIR "/sd-write.txt",
                          O_WRONLY | O_CREAT | O_TRUNC, 0666);
            if (fd >= 0)
                fdprintf(fd, "%s\n", text);
        }
        if (fd >= 0)
            close(fd);
    }
}
#endif /* HAVE_GUARDED_WRITES */

static void init(void) INIT_ATTR;
static void init(void)
{
    int rc;
    bool mounted = false;

    system_init();
    core_allocator_init();
    kernel_init();
#ifdef SAMSUNG_YPR0N
    wdt_set_main();
#endif

#if defined(HAVE_BOOTDATA) && !defined(BOOTLOADER)
    verify_boot_data();
#endif

#if defined(HAVE_DEVICEDATA) && !defined(BOOTLOADER)
    verify_device_data();
#endif

    /* early early early! */
    filesystem_init();

#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    set_cpu_frequency(CPUFREQ_NORMAL);
#ifdef CPU_COLDFIRE
    coldfire_set_pllcr_audio_bits(DEFAULT_PLLCR_AUDIO_BITS);
#endif
    cpu_boost(true);
#endif

    i2c_init();

    power_init();

    enable_irq();
#if defined(CPU_ARM_CLASSIC)
    enable_fiq();
#endif
    /* current_tick should be ticking by now */
    CHART("ticking");

    unicode_init();
    lcd_init();
#ifdef HAVE_REMOTE_LCD
    lcd_remote_init();
#endif
    FOR_NB_SCREENS(i)
        global_status.font_id[i] = FONT_SYSFIXED;
    font_init();

#ifdef SAMSUNG_YPR0N
    /* Then the battery can't be read either, and nothing would switch the
     * player off before it is empty */
    if (!pmu_identified())
    {
        lcd_clear_display();
        lcd_puts(0, 1, "Power chip not recognised.");
        lcd_puts(0, 2, "The battery can't be checked,");
        lcd_puts(0, 3, "so Rockbox doesn't start.");
        lcd_puts(0, 5, "Restarting in 10 seconds");
        lcd_update();
        sleep(HZ*10);
        system_reboot();
    }
#endif

    settings_reset();

    CHART(">show_logo");
    show_logo_boot();
    CHART("<show_logo");
    lang_init(core_language_builtin, language_strings,
              LANG_LAST_INDEX_IN_ARRAY);

#ifdef DEBUG
    debug_init();
#else
#ifdef HAVE_SERIAL
    serial_setup();
#endif
#endif

#if CONFIG_RTC
    CHART(">rtc_init");
    rtc_init();
#endif

    CHART(">adc_init");
    adc_init();

    CHART(">usb_init");
    usb_init();
#if CONFIG_USBOTG == USBOTG_ISP1362
    isp1362_init();
#elif CONFIG_USBOTG == USBOTG_M5636
    m5636_init();
#endif

    CHART(">backlight_init");
    backlight_init();

    CHART(">button_init");
    button_init();

    /* Don't initialize power management here if it could incorrectly
     * measure battery voltage, and it's not needed for charging. */
#if !defined(NEED_ATA_POWER_BATT_MEASURE) || \
    (CONFIG_CHARGING > CHARGING_MONITOR)
    CHART(">powermgmt_init");
    powermgmt_init();
#endif

#ifdef YPR0N_FAST_START
    unsigned int sound_id = sound_start();
#elif CONFIG_TUNER
    CHART(">radio_init");
    radio_init();
#endif
    prng_init();  /* After RTC */

#ifdef HAVE_HARDWARE_CLICK
    piezo_init();
#endif

    /* Keep the order of this 3 (viewportmanager handles statusbars)
     * Must be done before any code uses the multi-screen API */
    CHART(">gui_syncstatusbar_init");
    gui_syncstatusbar_init(&statusbars);
    CHART("<gui_syncstatusbar_init");
    CHART(">sb_skin_init");
    sb_skin_init();
    CHART("<sb_skin_init");
    CHART(">gui_sync_wps_init");
    gui_sync_skin_init();
    CHART("<gui_sync_wps_init");
    CHART(">viewportmanager_init");
    viewportmanager_init();
    CHART("<viewportmanager_init");

    CHART(">storage_init");
    rc = storage_init();
    CHART("<storage_init");
    if(rc)
    {
        lcd_clear_display();
        lcd_putsf(0, 1, "Disk error: %d", rc);
        lcd_puts(0, 3, "Press button to debug");
        lcd_update();
#ifdef SAMSUNG_YPR0N
        start_end();
#endif
        while(!(button_get(true) & BUTTON_REL)); /* DO NOT CHANGE TO ACTION SYSTEM */
#ifdef HAVE_DBG_PORTS
        dbg_ports();
#endif
        panicf("disk: %d", rc);
    }

#if defined(NEED_ATA_POWER_BATT_MEASURE) && \
    (CONFIG_CHARGING <= CHARGING_MONITOR)
    /* After storage_init(), ATA power must be on, so battery voltage
     * can be measured. Initialize power management if it was delayed. */
    powermgmt_init();
#endif
#ifdef HAVE_EEPROM_SETTINGS
    CHART(">eeprom_settings_init");
    eeprom_settings_init();
    CHART("<eeprom_settings_init");
#endif

#ifndef HAVE_USBSTACK
    usb_start_monitoring();
    while (usb_detect() == USB_INSERTED)
    {
#ifdef HAVE_EEPROM_SETTINGS
        firmware_settings.disk_clean = false;
#endif
        /* enter USB mode early, before trying to mount */
        if (button_get_w_tmo(HZ/10) == SYS_USB_CONNECTED)
#if CONFIG_STORAGE_HAS(MMC)
            if (!mmc_touched() ||
                (mmc_remove_request() == SYS_HOTSWAP_EXTRACTED))
#endif
            {
                gui_usb_screen_run(true, button_get_data());
                mounted = true; /* mounting done @ end of USB mode */
            }
#ifdef HAVE_USB_POWER
        /* if there is no host or user requested no USB, skip this */
        if (usb_powered_only())
            break;
#endif
    }
#endif

    if (!mounted)
    {
        CHART(">disk_mount_all");
        rc = disk_mount_all();
        CHART("<disk_mount_all");
#ifdef HAVE_DRIVE_VOLUME_RANGES
        /* Only the card counts: that Rockbox can go on without it is not for
         * the other drive to say */
        if (volume_drive(0) < 0)
            rc = 0;
#endif
        if (rc<=0)
        {
            int line=0;
            lcd_clear_display();
            lcd_putsf(0, line++, "No partition found (%d).", rc);
#ifndef USB_NONE
            lcd_puts(0, line++, "Insert USB cable");
            lcd_puts(0, line++, "and fix it.");
#elif !defined(DEBUG) && !CONFIG_STORAGE_HAS(RAMDISK)
            lcd_puts(0, line++, "Rebooting in 5s");
#endif
            lcd_puts(0, line++, rbversion);

#ifdef STORAGE_GET_INFO
            struct storage_info sinfo;
            storage_get_info(0, &sinfo);
#ifdef MAX_PHYS_SECTOR_SIZE
            lcd_putsf(0, line++, "id: '%s' s:%u*%u", sinfo.product, sinfo.sector_size, sinfo.phys_sector_mult);
#else
            lcd_putsf(0, line++, "id: '%s' s:%u", sinfo.product, sinfo.sector_size);
#endif
#endif
            struct partinfo pinfo;
            for (int i = 0 ; i < NUM_VOLUMES ; i++) {
                disk_partinfo(i, &pinfo);
                if (pinfo.type)
                    lcd_putsf(0, line++, "P%d T%02x S%llx",
                              i, pinfo.type, (unsigned long long)pinfo.size);
            }
            lcd_update();

#if defined(MAX_VIRT_SECTOR_SIZE) && defined(DEFAULT_VIRT_SECTOR_SIZE)
#ifdef HAVE_MULTIDRIVE
            for (int i = 0 ; i < NUM_DRIVES ; i++)
#endif
                disk_set_sector_multiplier(IF_MD(i,) DEFAULT_VIRT_SECTOR_SIZE/SECTOR_SIZE);
#endif

#ifndef USB_NONE
#ifdef SAMSUNG_YPR0N
            start_end();
#endif
            usb_start_monitoring();
            while(button_get(true) != SYS_USB_CONNECTED) {};
            gui_usb_screen_run(true, button_get_data());
#elif !defined(DEBUG) && !CONFIG_STORAGE_HAS(RAMDISK)
            sleep(HZ*5);
#endif

#if !defined(DEBUG) && !CONFIG_STORAGE_HAS(RAMDISK)
            system_reboot();
#else
            rc = disk_mount_all();
            if (rc <= 0) {
                lcd_putsf(0, 4, "Error mounting: %08x", rc);
                lcd_update();
                sleep(HZ*5);
                system_reboot();
            }
#endif
        }
    }

#ifndef YPR0N_FAST_START
    CHART(">pcm_init");
    pcm_init();
#endif
    dsp_init();

#if defined(YPR0N_FAST_START) && defined(YPR0N_BACKGROUND_CHECK)
    /* Radio and sound are up before the thread of the check reads the card */
    if (sound_id)
        thread_wait(sound_id);
    sound_id = 0;
#endif
#ifdef YPR0N_BOX
    CHART(">switches");
    box_switches_read();
#endif
#ifdef HAVE_GUARDED_WRITES
    CHART(">allow_writes");
    allow_writes();
#endif
#ifdef YPR0N_FAST_START
    if (sound_id)
        thread_wait(sound_id);
#endif
#ifdef SAMSUNG_YPR0N
    CHART(">crash_report");
    crash_report();     /* if the last run ended in one */
#ifdef YPR0N_BOX_SAVES
    CHART(">box_save");
    box_save();         /* what it did before that. Takes 20 s at most */
#endif
#endif
#ifdef YPR0N_USB_HW
    usb_ypr0n_save_clocks();
#endif

    CHART(">settings_load");
    settings_load();
    CHART("<settings_load");

#if defined(BUTTON_REC) || \
    (CONFIG_KEYPAD == GIGABEAT_PAD) || \
    (CONFIG_KEYPAD == IPOD_4G_PAD) || \
    (CONFIG_KEYPAD == IRIVER_H10_PAD)
    if (global_settings.clear_settings_on_hold &&
#ifdef SETTINGS_RESET
    /* Reset settings if holding the reset button. (Rec on Archos,
       A on Gigabeat) */
    ((button_status() & SETTINGS_RESET) == SETTINGS_RESET))
#else
    /* Reset settings if the hold button is turned on */
    (button_hold()))
#endif
    {
        splash(HZ*2, str(LANG_RESET_DONE_CLEAR));
        settings_reset();
    }
#endif
    CHART(">init_battery_tables");
    init_battery_tables();
    CHART("<init_battery_tables");
#ifdef HAVE_DIRCACHE
    CHART(">init_dircache(true)");
    rc = init_dircache(true);
    CHART("<init_dircache(true)");
#ifdef HAVE_TAGCACHE
    if (rc < 0)
        tagcache_remove_statefile();
#endif /* HAVE_TAGCACHE */
#endif /* HAVE_DIRCACHE */

    CHART(">settings_apply(true)");
    settings_apply(true);
    CHART("<settings_apply(true)");
#ifdef HAVE_DIRCACHE
    CHART(">init_dircache(false)");
    init_dircache(false);
    CHART("<init_dircache(false)");
#endif
#ifdef HAVE_TAGCACHE
    CHART(">init_tagcache");
    init_tagcache();
    CHART("<init_tagcache");
#endif

#ifdef HAVE_EEPROM_SETTINGS
    if (firmware_settings.initialized)
    {
        /* In case we crash. */
        firmware_settings.disk_clean = false;
        CHART(">eeprom_settings_store");
        eeprom_settings_store();
        CHART("<eeprom_settings_store");
    }
#endif
    playlist_init();
    tree_mem_init();
    filetype_init();

    shortcuts_init();

    CHART(">audio_init");
    audio_init();
    CHART("<audio_init");
    talk_announce_voice_invalid(); /* notify user w/ voice prompt if voice file invalid */

#ifdef HAVE_WIFI
    wifi_init();
#endif

    /* runtime database has to be initialized after audio_init() */
    cpu_boost(false);

#if CONFIG_CHARGING
    car_adapter_mode_init();
#endif
#ifdef IPOD_ACCESSORY_PROTOCOL
    iap_setup(global_settings.serial_bitrate);
#endif
#ifdef HAVE_ACCESSORY_SUPPLY
    accessory_supply_set(global_settings.accessory_supply);
#endif
#ifdef HAVE_LINEOUT_POWEROFF
    lineout_set(global_settings.lineout_active);
#endif
#ifdef HAVE_HOTSWAP_STORAGE_AS_MAIN
    CHART("<check_bootfile(false)");
    check_bootfile(false); /* remember write time and filesize */
    CHART(">check_bootfile(false)");
#endif
    CHART("<settings_apply_skins");
    settings_apply_skins();
    CHART(">settings_apply_skins");
#ifdef YPR0N_IDLE_WFI_SAFE
    save_cpu_pauses();
#endif
}

#ifdef CPU_PP
void cop_main(void) MAIN_NORETURN_ATTR;
void cop_main(void)
{
/* This is the entry point for the coprocessor
   Anyone not running an upgraded bootloader will never reach this point,
   so it should not be assumed that the coprocessor be usable even on
   platforms which support it.

   A kernel thread is initially setup on the coprocessor and immediately
   destroyed for purposes of continuity. The cop sits idle until at least
   one thread exists on it. */

#if NUM_CORES > 1
    system_init();
    kernel_init();
    /* This should never be reached */
#endif
    while(1) {
        sleep_core(COP);
    }
}
#endif /* CPU_PP */

#endif /* CONFIG_PLATFORM & PLATFORM_HOSTED */
