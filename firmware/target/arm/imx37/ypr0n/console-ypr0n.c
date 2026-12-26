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
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "font.h"
#include "ramlog.h"
#include "console-ypr0n.h"

extern struct font sysfont; /* built in, 6x8, one byte per column */

#define CHAR_W  6
#define CHAR_H  8

static volatile uint8_t *con_fb;
static int con_stride, con_bpp, con_x, con_y;

void con_init(void *fb, int stride, int bpp)
{
    con_fb = bpp == 16 || bpp == 24 || bpp == 32 ? fb : NULL;
    con_stride = stride;
    con_bpp = bpp;
    con_x = con_y = 0;
}

void *con_buffer(void)
{
    return (void *)con_fb;
}

static const unsigned char *glyph_bits(unsigned char c)
{
    unsigned int glyph = c - sysfont.firstchar;
    if (glyph >= (unsigned int)sysfont.size)
        glyph = '?' - sysfont.firstchar;
    /* Equal glyphs are stored once */
    return sysfont.bits + ((const uint16_t *)sysfont.offset)[glyph];
}

void con_big(int x, int y, int scale, const char *text)
{
    con_big_invert(x, y, scale, text, false);
}

void con_big_invert(int x, int y, int scale, const char *text, bool invert)
{
    if (!con_fb || con_bpp != 24)
        return;

    for (; *text; text++, x += CHAR_W * scale)
    {
        if (scale < 1 || x < 0 || y < 0 || x + CHAR_W * scale > LCD_WIDTH ||
            y + CHAR_H * scale > LCD_HEIGHT)
            return;

        const unsigned char *bits = glyph_bits(*text);

        for (int py = 0; py < CHAR_H * scale; py++)
            for (int px = 0; px < CHAR_W * scale * 3; px++)
                con_fb[(y + py) * con_stride + x * 3 + px] =
                    (bits[px / 3 / scale] >> (py / scale) & 1) != invert ?
                    0xff : 0;
    }
}

/* Black or white, so the order of the colours does not matter */
static void draw_char(int col, int line, unsigned char c)
{
    if (!con_fb || col >= CON_COLS || line >= CON_LINES)
        return;

    const unsigned char *bits = glyph_bits(c);

    for (int y = 0; y < CHAR_H; y++)
    {
        volatile uint8_t *p = con_fb + (line * CHAR_H + y) * con_stride +
                              col * CHAR_W * con_bpp / 8;
        for (int x = 0; x < CHAR_W; x++)
            for (int b = 0; b < con_bpp / 8; b++)
                *p++ = bits[x] >> y & 1 ? 0xff : 0;
    }
}

static void clear_line(int line)
{
    for (int i = 0; i < CON_COLS; i++)
        draw_char(i, line, ' ');
}

void con_clear(void)
{
    for (int i = 0; i < CON_LINES; i++)
        clear_line(i);
    con_x = con_y = 0;
}

static void new_line(void)
{
    con_x = 0;
    con_y = (con_y + 1) % CON_LINES;
    clear_line(con_y);
    /* A gap shows where the newest text ends */
    clear_line((con_y + 1) % CON_LINES);
}

void con_printf(const char *fmt, ...)
{
    char buf[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof (buf), fmt, ap);
    va_end(ap);

    ramlog_write(buf, strlen(buf));

    for (const char *s = buf; *s; s++)
    {
        if (*s != '\n')
        {
            if (con_x >= CON_COLS)
                new_line();
            draw_char(con_x++, con_y, *s);
        }
        else
            new_line();
    }
}

void con_status(int line, const char *fmt, ...)
{
    char buf[CON_COLS + 1];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof (buf), fmt, ap);
    va_end(ap);

    int len = strlen(buf);
    for (int i = 0; i < CON_COLS; i++)
        draw_char(i, line, i < len ? buf[i] : ' ');
}
