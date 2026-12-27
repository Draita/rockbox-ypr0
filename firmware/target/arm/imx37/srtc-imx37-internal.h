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

#ifndef SRTC_IMX37_INTERNAL_H
#define SRTC_IMX37_INTERNAL_H

#include "imx37.h"
#include "ccm-imx37.h"

#define TZIC_PND(n)         REG32(TZIC_BASE_ADDR + 0xd00 + 4 * (n))
#define SRTC_LPSAR          REG32(SRTC_BASE_ADDR + 0x08)
#define SRTC_LPCR           REG32(SRTC_BASE_ADDR + 0x10)
#define LPCR_EN_LP          (1 << 3)
#define SRTC_LPSR           REG32(SRTC_BASE_ADDR + 0x14)
#define LPSR_ALP            (1 << 3)
#define CG_RTC              CCM_GATE(4, 13)

/* The clock, see srtc-imx37.c */
void srtc_sync(void);
uint32_t srtc_seconds(void);
uint64_t srtc_ticks(void);
void srtc_alarm(unsigned int seconds);
bool srtc_alarm_came(void);
bool srtc_alarm_works(void);

#endif /* SRTC_IMX37_INTERNAL_H */
