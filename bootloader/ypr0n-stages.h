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
#ifndef YPR0N_STAGES_H
#define YPR0N_STAGES_H

/* The stages of the test program, see docs/YPR0-NATIVE.md. Each is called with
 * interrupts, tick, I2C, buttons and the text console running. A stage feeds
 * the watchdog from its own loop with wdt_feed(), prints with con_printf()
 * and returns 0 if everything passed, < 0 if not. It may also not return.
 *
 * Owners define these in their own files under firmware/. For a stage that
 * nobody defines, boot.lds substitutes stage_not_built(). */
int stage_screen(void);
int stage_sd(void);
int stage_audio(void);
int stage_sleep(void);
/* Checksum of the first 4 MB of the card. False: no card, or an error */
bool stage_sd_crc(uint32_t *crc);

#ifdef YPR0N_USB_PROBE
int stage_usb(void);
#endif
#ifdef YPR0N_FLASH_PROBE
int stage_flash(void);
#endif
#ifdef YPR0N_PIN_PROBE
int stage_pin(void);
#endif

int stage_not_built(void);

/* Feeds the watchdog until a key goes down and returns it (BUTTON_x), or
 * BUTTON_NONE after `ticks`; TIMEOUT_BLOCK waits for ever */
int stage_wait_button(int ticks);

#endif /* YPR0N_STAGES_H */
