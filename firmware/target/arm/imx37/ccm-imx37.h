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
#ifndef CCM_IMX37_H
#define CCM_IMX37_H

#include <stdbool.h>

/* Clock gates: register CCGRn * 16 + field, as in the BSP's clock.c. Only
 * clocks that drivers here need are listed. */
#define CCM_GATE(reg, cg)   ((reg) * 16 + (cg))
#define CG_USB_PHY          CCM_GATE(0, 6)
#define CG_TMAX1            CCM_GATE(1, 0)  /* USB's way to the bus */
#define CG_TMAX2            CCM_GATE(1, 1)  /* eSDHC's way to the bus */
#define CG_I2C1             CCM_GATE(1, 14)
#define CG_I2C2             CCM_GATE(1, 15)
#define CG_GPT_IPG          CCM_GATE(2, 7)
#define CG_GPT              CCM_GATE(2, 8)
#define CG_USB_AHB          CCM_GATE(2, 11)
#define CG_USB              CCM_GATE(2, 12) /* runs from PLL3 */
#define CG_SDHC1_IPG        CCM_GATE(2, 13)
#define CG_SDHC1            CCM_GATE(2, 14)
#define CG_SSI1_IPG         CCM_GATE(3, 7)
#define CG_SSI1             CCM_GATE(3, 8)
#define CG_SSI2_IPG         CCM_GATE(3, 9)
#define CG_SSI2             CCM_GATE(3, 10)
#define CG_SSI_EXT1         CCM_GATE(3, 11)
#define CG_SSI_EXT2         CCM_GATE(3, 12)
#define CG_CSPI3_IPG        CCM_GATE(4, 11)
#define CG_CSPI3            CCM_GATE(4, 12)
#define CG_IPU_DI           CCM_GATE(4, 14)
#define CG_IPU              CCM_GATE(4, 15)
#define CG_SDMA             CCM_GATE(5, 0)
#define CG_SPBA             CCM_GATE(5, 1)
#define CG_EMI_SLOW         CCM_GATE(5, 13) /* the flash; only looked at */
#define CG_GPC_DVFS         CCM_GATE(5, 15)

/* Switch a clock on (running and wait mode), or off again. Off only works
 * for a clock that was switched on here and was off before; clocks that were
 * found running stay on. Counts, so every on needs its own off. */
void ccm_gate(int gate, bool on);
bool ccm_gate_is_on(int gate);

/* Whether the CCM waits for an answer from the IPU when clocks change. The
 * only thing here, next to the gates, that writes a register which others
 * share, and it can only change CCDR bit 17 (IPU_HS_MASK). Nobody else may
 * write CCDR. Allowed when the display clock goes on or off, in the order of
 * Samsung's kernel: 0xc0025900 switches the clock on (0xc0023e64) and then
 * clears the bit, 0xc002592c switches it off (0xc0023e90) and then sets it.
 * And around sleep levels 2 and 3, when the IPU can't answer. */
void ccm_ipu_handshake(bool on);
bool ccm_ipu_has_handshake(void);

/* Current rates in Hz, computed from the registers. PLL is 1 to 3. */
unsigned int ccm_get_pll(int pll);
unsigned int ccm_get_arm(void);
unsigned int ccm_get_ahb(void);
unsigned int ccm_get_ipg(void);
unsigned int ccm_get_perclk(void);

#endif /* CCM_IMX37_H */
