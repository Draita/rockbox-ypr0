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
#include "ascodec-target.h"

/* Every value that may be written to the AS3543, from hosted Rockbox
 * (as3514.c, rtc_as3514.c, backlight-ypr0.c) and Samsung's kernel (addresses
 * below). A wrong value in the wrong register of this chip can destroy the
 * player, so this list only ever gets longer with a source.
 *
 * Never on it, although Samsung writes some of them: the supply voltages 0x17
 * and 0x18.1 to 0x18.5, the charger 0x19 (its one exception is not here but in
 * charger_write(), ascodec-ypr0n.c). The two of 0x18 that are here are the
 * codec's supplies, which are on by themselves after power-up: this only gives
 * them the kernel's values. pmu_write() has more conditions for them. */
static const struct
{
    uint8_t reg, sub;
    uint8_t value;      /* what the fixed bits must be */
    uint8_t free;       /* bits that may be anything */
} allowed[] =
{
    /* Headphones right: line out or headphones; source mixer or DAC; volume */
    { 0x02, 0, 0x00, 0xbf },
    /* Headphones left: mute, on, detection, volume */
    { 0x03, 0, 0x00, 0xdf },
    /* Microphone: supply off, and not unmuted */
    { 0x07, 0, 0x80, 0x1f },
    /* Line in right: muted, input 1 (radio), volume; bit 7 AS3543Init */
    { 0x0a, 0, 0x00, 0x9f },
    /* Line in left: muted, stereo, volume */
    { 0x0b, 0, 0x00, 0x1f },
    /* Both unmuted, for the radio (audiohw_set_monitor); volume limited below.
     * The kernel's as3543_fm_mute_put (0xc0181630) sets the same bit */
    { 0x0a, 0, 0x20, 0x9f },
    { 0x0b, 0, 0x20, 0x1f },
    /* DAC volume right, and left with mute */
    { 0x0e, 0, 0x00, 0x1f },
    { 0x0f, 0, 0x00, 0x3f },
    /* DAC clock from the internal PLL */
    { 0x12, 0, 0x00, 0x00 },
    /* Audioset 1: all off; DAC; DAC with gain */
    { 0x14, 0, 0x00, 0x00 },
    { 0x14, 0, 0x40, 0x00 },
    { 0x14, 0, 0x60, 0x00 },
    /* and the same two with line in 1 (audiohw_set_monitor) */
    { 0x14, 0, 0x44, 0x00 },
    { 0x14, 0, 0x64, 0x00 },
    /* Audioset 2: AGC off, with and without the mixer; AS3543InputMode */
    { 0x15, 0, 0x20, 0x40 },
    { 0x15, 0, 0x18, 0x00 },
    /* Audioset 3: common ground on; AS3543Init and AS3543InputMode */
    { 0x16, 0, 0x01, 0x00 },
    { 0x16, 0, 0x48, 0x00 },
    { 0x16, 0, 0x40, 0x00 },
#ifndef BOOTLOADER
    /* Supply of the codec, exactly as AS3543Init (0xc0181c30 to 0xc0181c4c)
     * sets it at every start of Linux; the player's report has both values */
    { 0x18, 6, 0x68, 0x00 },
    { 0x18, 7, 0x33, 0x00 },
#endif
    /* PLL of the codec: AS3543SetPLL (0xc0181b34), on and off */
    { 0x1a, 2, 0xcc, 0x00 },
    { 0x1a, 5, 0x00, 0x00 },
    { 0x1a, 5, 0x0c, 0x00 },
    { 0x1a, 7, 0x01, 0x00 },
    /* Backlight on, off, and brightness 1 to 15 (0 is left out below) */
    { 0x1b, 1, 0xb1, 0x00 },
    { 0x1b, 1, 0x00, 0x00 },
    { 0x1b, 3, 0x00, 0x78 },
    /* Power off: afe_system_off (0xc0027358) */
    { 0x20, 0, 0x03, 0x00 },
    /* Interrupts for charger changes and the end of charging */
    { 0x25, 0, 0x10, 0x00 },
    { 0x25, 0, 0x40, 0x00 },
    /* The clock, seconds since 1980 */
    { 0x2a, 0, 0x00, 0xff },
    { 0x2b, 0, 0x00, 0xff },
    { 0x2c, 0, 0x00, 0xff },
    { 0x2d, 0, 0x00, 0xff },
    /* Start measuring channel 3, the battery (r0Bat.ko) */
    { 0x2e, 0, 0x30, 0x00 },
};

int pmu_write_allowed(int reg, int sub, int value)
{
    if (value < 0 || value > 0xff)
        return 0;
    if (reg == 0x1b && sub == 3 && value == 0)
        return 0;
    /* as3514.c never sets a mixer input over 0 dB (MIXER_MAX_VOLUME) */
    if ((reg == 0x0a || reg == 0x0b) && (value & 0x20) &&
        (value & 0x1f) > 0x1b)
        return 0;

    for (unsigned int i = 0; i < sizeof (allowed) / sizeof (allowed[0]); i++)
        if (reg == allowed[i].reg && sub == allowed[i].sub &&
            (value & ~allowed[i].free) == allowed[i].value)
            return 1;

    return 0;
}
