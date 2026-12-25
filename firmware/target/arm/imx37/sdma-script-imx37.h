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
#ifndef SDMA_SCRIPT_IMX37_H
#define SDMA_SCRIPT_IMX37_H

/* Start addresses of the SDMA scripts in the ROM of the chip, as in the
 * player's own kernel (mxc_sdma_get_script_info, 0xc00269ec) and in the BSP's
 * mach-mx37/sdma_script_code.h. That kernel also loads 662 halfwords of code
 * into the SDMA's RAM. Nothing here needs those, so we do not load any. */
#define AP_2_AP_ADDR        642     /* memory to memory */
#define APP_2_MCU_ADDR      683     /* device on the AIPS bus to memory */
#define MCU_2_APP_ADDR      747
#define SHP_2_MCU_ADDR      892     /* device on the shared bus (SPBA) */
#define MCU_2_SHP_ADDR      961

#endif /* SDMA_SCRIPT_IMX37_H */
