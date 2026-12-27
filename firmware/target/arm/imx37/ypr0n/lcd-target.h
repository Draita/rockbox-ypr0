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
#ifndef LCD_TARGET_H
#define LCD_TARGET_H

#include <stdbool.h>
#include <stdint.h>
#include "imx37.h"

/* What the screen shows: 240x320, 3 bytes per pixel, blue first, no padding.
 * Same layout as Rockbox's own framebuffer and as Linux's. Uncached. */
#define FRAME               FRAME_BASE
#define FRAME_STRIDE        (LCD_WIDTH * 3)
#define FRAME_BYTES         (FRAME_STRIDE * LCD_HEIGHT)

/* For lcd-memframe.c; the updates are in lcd-ypr0n.c, because over SPI the
 * panel has to be sent the pixels as well */
#define LCD_FRAMEBUF_ADDR(col, row) ((fb_data *)FRAME + (row)*LCD_WIDTH + (col))
#define LCD_OPTIMIZED_UPDATE
#define LCD_OPTIMIZED_UPDATE_RECT

/* How the picture gets to the panel */
enum lcd_path
{
    LCD_PATH_NONE,
    LCD_PATH_SPI,       /* A: pixels over SPI into the panel's memory */
    LCD_PATH_IPU,       /* B: IPU set up by us */
    LCD_PATH_LINUX,     /* C: IPU as Linux left it, only our frame in it */
};
enum lcd_path lcd_get_path(void);

void lcd_set_active(bool active); /* lcd-memframe.c */

/* For the sound card's line in the log: it lost packets while drawing */
struct lcd_drawn
{
    unsigned long count, longest;   /* copies to the screen, us */
    unsigned long end;              /* usec_timer() after the last one */
    bool now;
};
extern volatile struct lcd_drawn lcd_drawn;

/** lcd-spi-ypr0n.c: the panel's controller. All return false on a time-out. **/
/* Reset and complete setup, display still off. rgb: picture comes from the
 * IPU, otherwise from the panel's own memory */
bool panel_setup(bool rgb);
bool panel_display_on(void);
/* Display off and sleep, about 0.2 s */
bool panel_off(void);
/* Pixels to the panel's memory. src is the top left pixel of the rectangle.
 * A full screen takes about half a second. */
bool panel_write_rect(const uint8_t *src, int stride,
                      int x, int y, int width, int height);

/** lcd-ipu-ypr0n.c **/
/* Let the running IPU show this frame instead. Only if its picture has exactly
 * the format of FRAME. That can't be seen if its memory reads as 0; then it
 * is only done if the caller knows the address that is shown now and that its
 * format is right. shown = 0: not known. */
bool ipu_take_over(uint32_t frame, uint32_t shown);
/* Complete setup. Stops it first if it runs. */
bool ipu_start(uint32_t frame);
void ipu_stop(void);
/* The state in the RAM log, test program only */
void ipu_log(const char *when);
/* Pictures sent in the next `ms` milliseconds; errors gets the error flags
 * that came up meanwhile, 0 = none */
int ipu_count_frames(int ms, uint32_t *errors);
/* Pixel clock divider: as in use, or as it would be set */
int ipu_divider(void);

#endif /* LCD_TARGET_H */
