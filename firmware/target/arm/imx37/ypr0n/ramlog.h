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
#ifndef RAMLOG_H
#define RAMLOG_H

#include <stdbool.h>
#include <stdint.h>

/* Text log at RAMLOG_ADDR (loader-info.h), for the next Linux start to pick up.
 * Three identical copies, RAMLOG_COPY_SIZE apart: struct ramlog_head, then
 * `length` bytes of plain text. When it is full the oldest lines go. */
#define RAMLOG_MAGIC        0x474c3052  /* "R0LG" in memory */
#define RAMLOG_COPIES       3
#define RAMLOG_COPY_SIZE    0x5000

struct ramlog_head
{
    uint32_t magic;
    uint32_t length;    /* bytes of text */
    uint32_t checksum;  /* start with length 0: 5381; per byte c * 33 + b */
};
#define RAMLOG_TEXT_SIZE    (RAMLOG_COPY_SIZE - (int)sizeof (struct ramlog_head))

/* Continue the newest valid log, or start an empty one */
void ramlog_init(void);
void ramlog_write(const char *text, int len);
void ramlog_puts(const char *text);             /* adds a newline */
void ramlog_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Bytes written since this start */
extern volatile uint32_t ramlog_total;
#ifdef YPR0N_DEBUG
/* Text at the end of the last copy, until the next write: for the black box. It
 * makes that copy the longest, so whoever saves the log takes it. There is
 * always room for it. sum: its checksum from 0, power: 33 to the power len, so
 * that this is short. */
#define RAMLOG_TAIL_SIZE    3072
#define RAMLOG_FULL         (RAMLOG_TEXT_SIZE - RAMLOG_TAIL_SIZE)
/* The text after position `from` of all that was ever written, which goes up by
 * what is returned. What is gone is left out. */
int ramlog_since(uint32_t *from, char *buf, int size);
void ramlog_tail(const char *text, int len, uint32_t sum, uint32_t power);
#else
#define RAMLOG_FULL         RAMLOG_TEXT_SIZE
#endif
/* The best copy, or NULL */
const struct ramlog_head *ramlog_find(void);

#endif /* RAMLOG_H */
