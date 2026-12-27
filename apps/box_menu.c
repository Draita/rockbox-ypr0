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
        if (!box_switch_set(gui_synclist_get_sel_pos(lists)))
            splash(HZ*3, "Can't be saved, so not changed");
        else if (gui_synclist_get_sel_pos(lists) == SW_IDLE_WFI &&
                 box_on(SW_IDLE_WFI))
            splash(HZ*4, "This probably freezes the player. To test only");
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

void box_menu(void)
{
    MENUITEM_STRINGLIST(menu, "DEBUG, not the normal one", NULL,
                        "Normal use, recorded", "Self test",
                        "Show last black box", "Switches");
    int selected = 0;

    while (1)
    {
        switch (do_menu(&menu, &selected, NULL, false))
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
