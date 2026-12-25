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

#ifndef _SUSPEND_H_
#define _SUSPEND_H_

#include <stdbool.h>
#include "config.h"
#include "gcc_extensions.h"

#ifdef HAVE_SUSPEND

enum suspend_result
{
    SUSPEND_OK,         /* slept and woke up again */
    SUSPEND_EXT_POWER,  /* a cable is connected, or can't tell */
    SUSPEND_CARD_BUSY,  /* a file on the memory card is still open */
    SUSPEND_FAILED,     /* anything else, or woke up at once */
};

enum storage_state
{
    STORAGE_WAIT,       /* no answer yet */
    STORAGE_OK,         /* same data as before the sleep */
    STORAGE_BAD,        /* read error or other data, before or after */
};

/* The order is suspend_check(), system_suspend(), suspend_storage_state(),
 * system_resume(), all from the main thread with playback stopped and
 * everything saved. The last two are needed whatever system_suspend() says. */

/* Changes nothing. The mode is a word for /sys/power/state, or on
 * the native YP-R0 the name of a level: doze, wait, stop. */
enum suspend_result suspend_check(const char *mode);

/* Sleep, once. Comes back with the screen on. Nothing in here touches a file
 * after waking up, and no other thread gets to run. */
enum suspend_result system_suspend(const char *mode);

/* Reads the internal storage again and compares. Waits up to timeout ms without
 * letting other threads run. Can be called again while it is STORAGE_WAIT.
 * Nothing may be written, by nobody, before this is STORAGE_OK. */
enum storage_state suspend_storage_state(int timeout);

/* For STORAGE_BAD. Writes nothing to any storage, doesn't come back. */
void suspend_power_off(void) NORETURN_ATTR;

/* Storage, memory card, sound and backlight timeout. The card comes back
 * later. Returns false if the internal storage stays read-only. */
bool system_resume(void);

/* The card in the slot isn't mounted yet */
bool suspend_card_busy(void);

#endif /* HAVE_SUSPEND */
#endif /* _SUSPEND_H_ */
