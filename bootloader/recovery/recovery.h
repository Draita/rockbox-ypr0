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
#ifndef RECOVERY_H
#define RECOVERY_H

#include <stdio.h>
#include "config.h"
#include "system.h"
#include "../kernel-internal.h"
#include "button.h"
#include "adc.h"
#include "power.h"
#include "ascodec.h"
#include "string.h"
#include "imx37.h"
#include "gpio-imx37.h"
#include "i2c-imx37.h"
#include "ascodec-target.h"
#include "backlight-target.h"
#include "lcd-target.h"
#include "console-ypr0n.h"
#include "loader-info.h"
#include "native-start.h"
#include "ramlog.h"

/* The start menu. One program for two places: started by nativeboot from the
 * running Linux, for now, and later by MBoot before Linux. Only the hand-over
 * data tell them apart. See utils/ypr0tools/startmenu. */

#define MENU_TIME       55          /* seconds without a key: switch off */
#define MENU_MAX        300         /* without a PC, e.g. for a pin that floats */
#define POWER_TIME      20          /* to hold Power for the restart */
#define PAGE_TIME       20
#define HANG_TIME       45          /* less than the loader's watchdog, 60 */
#define DEBOUNCE        (HZ/20)     /* ticks, as no_press_tick() in Rockbox */
#define MIN_BATTERY     3623        /* mV, as nativeboot */
#define MIN_WRITE       3470        /* mV, battery_level_disksafe in Rockbox */

/* Set in main.c: started by nativeboot from the running Linux */
extern bool from_linux;

/** For the guard, the first thing that runs before Linux: what was being done
 ** when the player restarted. As in its guard.h. **/
#define MARKER          ((volatile uint32_t *)(0x4041f800 + NOCACHE_BASE))
#define MARKER_MAGIC    0x4b4d3052  /* "R0MK" in memory */
#define STEP_NONE       0
#define STEP_MENU       1
#define STEP_LOADING    2
#define STEP_LINUX      16          /* LightROM at the next start */

#define LINE        20              /* pixels, for text of twice the size */
#define COLUMNS     19

enum { ITEM_ROCKBOX,
#ifdef YPR0N_USB_HW
    ITEM_USB,
#endif
    ITEM_WHY, ITEM_LIGHTROM, ITEM_OFF };
extern const char * const items[];

/* Why the USB Drive opened: set by menu() before it returns that item */
extern const char *open_why;

/* The tick from which MENU_MAX counts, menu.c */
extern long max_since;

/* Why the menu is up: the reason text, first line shown. Set in main.c and
 * start.c. */
extern const char *why_menu;
extern bool native_failed;     /* the start failed, or was chosen with a cable in: USB Drive */

/* One file per part; the parts call each other through these */
void set_marker(uint32_t step);
void button_tick(void);
void feed(void);
int wait_button(int ticks);
void send(int y, int height);
void draw_line(int y, int height, const char *text, bool invert);
void draw_why(int y, const char *text);
void draw_page(const char *title, const char *text);
void show_page(const char *title, const char *text);
void draw_pins(void);
void NORETURN_ATTR start_lightrom(void);
void start_rockbox(void);
void what_went_wrong(void);
void NORETURN_ATTR switch_off(void);
int menu(void);

#ifdef YPR0N_USB_HW
/* usb.c: the card for a PC. Stop before Rockbox or LightROM starts: the
 * controller writes to memory by itself. */
enum usb_drive { USB_NO_CABLE, USB_CHARGER, USB_WAITING, USB_CONNECTED, USB_EJECTED };
void usb_drive_start(void);
enum usb_drive usb_drive_state(void);
bool usb_drive_stop(void);
bool usb_drive_pc_here(void);
void usb_drive_run(const char *why);
#endif

#endif
