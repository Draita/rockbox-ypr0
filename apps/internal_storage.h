/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 The Rockbox team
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

#ifndef INTERNAL_STORAGE_H
#define INTERNAL_STORAGE_H

#include <stdbool.h>
#include "config.h"

/* The internal storage of the YP-R0, only to read. Nothing at the start opens
 * it: only the owner, who goes there or plays something from it. All of this is
 * for the main thread, and what opens it takes some seconds, with a message. */

#ifdef HAVE_NAND_PRESENT
/* Its name in the root while it is closed, or false */
bool internal_offer(char *name);
/* True if `path` isn't on it, or if it is open now */
bool internal_open(const char *path);
/* The same for a playlist, its songs and its control file. Reads the file. */
bool internal_open_list(const char *file);
/* It needs it, and it isn't open. Never opens it. */
bool internal_missing(const char *file);
/* True, and says it, if `path` is on it: nothing can be changed there. The
 * layers below refuse it as well, this only comes before the questions. */
bool internal_refuses(const char *path);
/* The setting */
void internal_set(bool on);
/* Before and after a sleep: that can end in a switch-off when nothing can be
 * written any more, and is no freeze */
void internal_sleep(bool sleeps);
/* After a start that switched it off: why, on the screen */
void internal_tell(void);
#else
#define internal_open(path)         true
#define internal_open_list(file)    true
#define internal_missing(file)      false
#define internal_refuses(path)      false
#define internal_sleep(sleeps)      do {} while (0)
#endif

#endif /* INTERNAL_STORAGE_H */
