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
/* The start screen of the debug build, so that nobody takes it for his normal
 * Rockbox. */

#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "lcd.h"
#include "menu.h"
#include "plugin.h"
#include "rbpaths.h"
#include "splash.h"
#include "box_debug.h"
#include "blackbox-ypr0n.h"

static void show_last(void)
{
    char name[MAX_PATH];

    if (box_newest(name, sizeof (name)))
        plugin_load(VIEWERS_DIR "/text_viewer.rock", name);
    else
        splash(HZ*3, "Nothing saved yet");
}

static const char *switch_line(int item, void *data, char *buffer, size_t size)
{
    (void)data;
    snprintf(buffer, size, "%s: %s", box_switch_name(item),
             box_on(item) ? "on" : "off");
    return buffer;
}

static int switch_pressed(int action, struct gui_synclist *lists)
{
    if (action == ACTION_STD_OK)
    {
        const int s = gui_synclist_get_sel_pos(lists);
        const bool on = !box_on(s);

        if (SW_BY_HAND >> s & 1)
        {
            if (on && (s == SW_IDLE_WFI || s == SW_IDLE_PLAIN))
                splash(0, "This can freeze the player. "
                          "Press Select on the player to do it");
            else if (!on && s == SW_USB_CONSOLE)
                splash(0, "A PC can then change all on the card. "
                          "Press Select on the player to do it");
            else
                splash(0, "Press Select on the player to do it");
            if (!box_real_press(HZ*8))
            {
                splash(HZ, "Not changed");
                return ACTION_REDRAW;
            }
        }
        if (!box_switch_set(s, on))
            splash(HZ*3, "Can't be saved, so not changed");
        return ACTION_REDRAW;
    }
    return action;
}

static void show_switches(void)
{
    struct simplelist_info info;

    simplelist_info_init(&info, "DEBUG: switches", SW_COUNT, NULL);
    info.get_name = switch_line;
    info.action_callback = switch_pressed;
    simplelist_show_list(&info);
}

/* Nobody there, as after a restart in a pocket: then normal use */
static long last_press;
static unsigned int presses;
static bool nobody;

static int wait_for_press(int action, const struct menu_item_ex *item,
                          struct gui_synclist *lists)
{
    (void)item;
    (void)lists;
    /* Not the actions: a button that is stuck gives those for ever */
    if (presses != box_presses())
    {
        presses = box_presses();
        last_press = current_tick;
    }
    else if (TIME_AFTER(current_tick, last_press + HZ*60))
    {
        nobody = true;
        return ACTION_STD_CANCEL;
    }
    return action;
}

void box_menu(void)
{
    MENUITEM_STRINGLIST(menu, "DEBUG, not the normal one", wait_for_press,
                        "Normal use, recorded", "Self test",
                        "Show last black box", "Switches");
    int selected = 0;

    if (box_idle_dropped())
        splash(HZ*4, "The last session hung: \"idle stops cpu\" is off again");
    while (1)
    {
        last_press = current_tick;
        const int item = do_menu(&menu, &selected, NULL, false);
        if (nobody)
        {
            box_text("nobody: normal");
            return;
        }
        switch (item)
        {
        case 0:
            box_text("normal use");
            return;
        case 1:
            box_selftest();
            break;
        case 2:
            show_last();
            break;
        case 3:
            show_switches();
            break;
        }
    }
}
