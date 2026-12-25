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
#include <stddef.h>
#include "config.h"
#include "imx37.h"
#include "loader-info.h"

const struct loader_info *loader_info_get(void)
{
    /* The compiler must not see through this address */
    const struct loader_info *info;
    asm ("" : "=r"(info) : "0"(LOADER_INFO_ADDR));

    if (info->magic != LOADER_INFO_MAGIC ||
        info->version != LOADER_INFO_VERSION || info->stage > STAGE_ROCKBOX)
        return NULL;

    return info;
}
