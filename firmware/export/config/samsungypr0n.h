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

/* Samsung YP-R0 without Linux, see docs/YPR0-NATIVE.md. The build that runs
 * under Samsung's Linux is samsungypr0.h. */

#define CONFIG_PLATFORM (PLATFORM_NATIVE)

/* For Rolo and boot loader */
#define MODEL_NUMBER 134
#define MODEL_NAME   "Samsung YP-R0 (native)"

#define CONFIG_CPU IMX37
#define CONFIG_I2C I2C_IMX37
/* As the previous system leaves it. Only changed in a build with
 * -DYPR0N_CPUFREQ, see cpufreq-imx37.c: 200 MHz at a lower voltage when there
 * is little to do. */
#define CPU_FREQ   532000000
#ifdef YPR0N_CPUFREQ
#define HAVE_ADJUSTABLE_CPU_FREQ
#define HAVE_GUI_BOOST  /* the first button already, 200 MHz is slow for lists */
#endif

/* Everything is on the microSD card. The internal flash has no driver, on
 * purpose, unless built with YPR0N_FLASH_VOLUME: then it is drive 1, only to
 * read, see docs/YPR0-FLASH.md. */
#if defined(YPR0N_FLASH_VOLUME) && defined(YPR0N_FLASH_READ) && \
    !defined(YPR0N_FLASH_PROBE) && !defined(BOOTLOADER)
#define CONFIG_STORAGE (STORAGE(0, SD) | STORAGE(1, NAND))
#define NUM_DRIVES 2
#define HAVE_NAND_PRESENT           /* drive 1 is there once the flash is open */
#define HAVE_STORAGE_READONLY       /* drive 1 can only be read */
#define HAVE_DRIVE_VOLUME_RANGES    /* the card is always volume 0, see disk.c */
#ifdef YPR0N_USB
#define HAVE_MULTI_SD_READONLY      /* sd_readonly(), for the card as drive 0 */
#endif
#else
#define CONFIG_STORAGE STORAGE(0, SD)
#define NUM_DRIVES 1
#endif
#define HAVE_HOTSWAP
#define HAVE_MULTIVOLUME
#define HAVE_HOTSWAP_STORAGE_AS_MAIN    /* the card is all there is */
/* The common SD layer, above sd-ypr0n.c. Without SDMMC_HOST_CMD23: its number
 * is also that of a write command (ACMD23) */
#define SDMMC_HOST_NUM_SD_CONTROLLERS 1
#define SDMMC_HOST_WIDE_BUS
#define SDMMC_HOST_HIGH_SPEED
/* The faster ways to read, see sd-ypr0n.c: what doesn't work is switched off,
 * and may then not cost the read. Off unless built with EXTRA_DEFINES. */
#if defined(YPR0N_SD_HIGH_SPEED) || defined(YPR0N_SD_DMA)
#define SDMMC_HOST_CHECK_CARD
#define SDMMC_HOST_RETRIES 3
#endif
/* Writing: the same commands, but not up to 10 ms of waiting after each */
#ifdef YPR0N_SD_WRITE_POLL
#define SDMMC_HOST_BUSY_POLL
#endif
/* The card is only read... */
#define HAVE_READONLY_STORAGE
/* ...unless /.rocknative/allow-writes is on it: then that folder and /Playlists
 * can be written, see sd-guard.c. Otherwise the driver has no write command. */
#if !defined(YPR0N_SD_READONLY) && !defined(BOOTLOADER)
#define HAVE_GUARDED_WRITES
/* The settings are saved from this thread, through the file system, the guard
 * and the driver. By calculation that takes up to about 2400 bytes. */
#define SD_THREAD_STACK_SIZE 0xc00
#endif

/** Screen: the same layout as under Linux **/
#define CONFIG_LCD LCD_YPR0N
#define HAVE_LCD_COLOR
#define LCD_WIDTH  240
#define LCD_HEIGHT 320
/* sqrt(240^2 + 320^2) / 2.6 = 153.8 */
#define LCD_DPI 154
#define LCD_DEPTH  24
#define LCD_PIXELFORMAT RGB888
#define HAVE_LCD_ENABLE
#define HAVE_LCD_SCANOUT        /* plugins can draw in what the screen shows */

#define HAVE_BACKLIGHT
#define HAVE_BACKLIGHT_BRIGHTNESS
/* Samsung uses nothing over 15 */
#define MIN_BRIGHTNESS_SETTING      1
#define MAX_BRIGHTNESS_SETTING      15
#define DEFAULT_BRIGHTNESS_SETTING  4
#define CONFIG_BACKLIGHT_FADING     BACKLIGHT_FADING_SW_SETTING

/** Features **/
#define HAVE_ALBUMART
#define HAVE_BMP_SCALING
#define HAVE_JPEG
#define HAVE_QUICKSCREEN
#define HAVE_TAGCACHE
#define HAVE_HOTKEY
#define AB_REPEAT_ENABLE
#define ACTION_WPSAB_SINGLE ACTION_WPS_HOTKEY

#define CONFIG_KEYPAD SAMSUNG_YPR0_PAD
#define HAVE_HEADPHONE_DETECTION

/** AS3543: codec, power, clock **/
#define HAVE_AS3514
#define HAVE_AS3543
#define HAVE_SW_TONE_CONTROLS
#define CONFIG_RTC RTC_AS3514

#define HW_SAMPR_CAPS (SAMPR_CAP_44) /* 48 kHz would be 46.9, see pcm-ypr0n.c */

/** Radio: Si4709 with RDS, into the codec's line input. As under Linux. **/
#ifndef BOOTLOADER
#define CONFIG_TUNER SI4700
#define HAVE_RDS_CAP
#define CONFIG_RDS (RDS_CFG_POLL | RDS_CFG_PROCESS)
#define CONFIG_RDS_POLL_TICKS 4
#define HAVE_FMRADIO_IN
#define INPUT_SRC_CAPS SRC_CAP_FMRADIO
#endif

/** Power **/
#ifndef BOOTLOADER /* it asks for the charger, over I2C, in an interrupt */
#define HAVE_SW_POWEROFF
#endif
#define BATTERY_CAPACITY_DEFAULT 600
#define BATTERY_CAPACITY_MIN     600
#define BATTERY_CAPACITY_MAX     600
#define BATTERY_CAPACITY_INC     0
#define CONFIG_BATTERY_MEASURE   VOLTAGE_MEASURE
/* The chip charges, powermgmt-ypr0n.c starts and stops it */
#define CONFIG_CHARGING          CHARGING_MONITOR
#define HAVE_RESET_BATTERY_FILTER
/* Can sleep instead of powering off, see suspend-ypr0n.c */
#ifndef BOOTLOADER
#define HAVE_SUSPEND
#endif
#define CURRENT_NORMAL           24 /* measured under Linux */
#define CURRENT_BACKLIGHT        62

/* The card as a drive for a PC, see usb-ypr0n.c. Off unless Rockbox is built
 * with `make EXTRA_DEFINES=-DYPR0N_USB`. With YPR0N_USB_READONLY as well the PC
 * can't write, Rockbox still can. YPR0N_USB_AUDIO (with YPR0N_USB) compiles in
 * the USB sound card too, and drops USB_STORAGE_ONLY for it. YPR0N_USB_PROBE is
 * for the test program: it only looks if the USB block answers. */
#if defined(YPR0N_USB) && !defined(BOOTLOADER)
#define YPR0N_USB_HW
#define HAVE_USBSTACK
#define CONFIG_USBOTG           USBOTG_ARC
/* As this player always had: from its g_file_storage.ko */
#define USB_VENDOR_ID           0x04e8
#define USB_PRODUCT_ID          0x5124
#define USB_STORAGE_ONLY        /* the drive's own checks; no keys, no clock. With YPR0N_USB_AUDIO the sound card
                                   comes back in config.h: the PC can have the card as a sound card instead */
#ifdef YPR0N_USB_AUDIO
#define USB_ISO_RECV_SLOTS      40      /* packets of the sound card, 1 ms each */
#define USB_PRODUCT_ID_AUDIO    0x5125  /* as a sound card; the drive is 0x5124. Not in the public usb.ids list */
#endif
#ifdef YPR0N_DEBUG
#define USB_ENABLE_SERIAL       /* for boxusb-ypr0n.c, instead of the drive */
#define USB_PRODUCT_ID_CONSOLE  0x5126  /* a device of its own for Windows. Not in the public usb.ids list */
#endif
#define USB_FAIL_SOFT          /* what goes wrong ends USB, not Rockbox */
#define USB_STORAGE_OWN_BUFFER  /* 128 kB: a plugin may hold all other memory */
#define USB_EXTRA_STACK         0x800 /* checks the card after a PC had it */
#define HAVE_STORAGE_READONLY   /* the PC is told so */
#else
#if defined(YPR0N_USB_PROBE) && defined(BOOTLOADER)
#define YPR0N_USB_HW
#endif
#define USB_NONE
#endif

/* Internal storage, only to read: docs/YPR0-FLASH.md. Off unless Rockbox is
 * built with YPR0N_FLASH_READ and YPR0N_USB. Rockbox itself doesn't use it, a
 * PC sees it as a second drive. */
#if defined(YPR0N_FLASH_READ) && defined(YPR0N_USB_HW) && !defined(BOOTLOADER) \
    && !defined(YPR0N_FLASH_VOLUME) /* then drive 1 is the flash's LUN */
#define USB_STORAGE_FLASH_LUN
#endif

/** Memory **/
#define CODEC_SIZE         0x80000
/* As under Linux, so that the same plugins fit */
#define PLUGIN_BUFFER_SIZE 0x1000000

/* A CRC32 behind every plugin and codec, checked before they run */
#ifndef BOOTLOADER
#define HAVE_LC_CHECKSUM
#endif

#define BOOTFILE_EXT "r0n"
#define BOOTFILE     "rockbox." BOOTFILE_EXT
#define BOOTDIR      "/.rockbox"
