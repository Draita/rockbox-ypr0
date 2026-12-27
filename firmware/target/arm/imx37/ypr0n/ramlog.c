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
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#ifdef HOST_TEST /* on a PC, in plain memory */
extern char *ramlog_test_mem;
#define LOG_BASE    ramlog_test_mem
#define disable_irq_save() 0
#define restore_irq(x) (void)(x)
#include "ramlog.h"
#else
#include "config.h"
#include "system.h"
#include "imx37.h"
#include "mmu-imx37.h"
#include "loader-info.h"
#include "ramlog.h"

/* Never through the cache: a reset would lose what is still in it. Before the
 * MMU is on there is only the physical address. */
static char *log_base(void)
{
    uint32_t sctlr;
    asm volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    return (char *)RAMLOG_ADDR + (sctlr & 1 ? NOCACHE_BASE : 0);
}
#define LOG_BASE    log_base()
#endif

static uint32_t checksum_add(uint32_t sum, const char *text, int len)
{
    while (len-- > 0)
        sum = sum * 33 + (unsigned char)*text++;
    return sum;
}

static struct ramlog_head *copy_head(int n)
{
    return (struct ramlog_head *)(LOG_BASE + n * RAMLOG_COPY_SIZE);
}

static char *copy_text(int n)
{
    return (char *)(copy_head(n) + 1);
}

static bool copy_valid(int n)
{
    const struct ramlog_head *head = copy_head(n);
    return head->magic == RAMLOG_MAGIC &&
           head->length <= (uint32_t)RAMLOG_TEXT_SIZE &&
           head->checksum == checksum_add(5381, copy_text(n), head->length);
}

static int best_copy(void)
{
    int best = -1;
    for (int i = 0; i < RAMLOG_COPIES; i++)
        if (copy_valid(i) &&
            (best < 0 || copy_head(i)->length > copy_head(best)->length))
            best = i;
    return best;
}

const struct ramlog_head *ramlog_find(void)
{
    int best = best_copy();
    return best < 0 ? NULL : copy_head(best);
}

void ramlog_init(void)
{
    int best = best_copy();

    for (int i = 0; i < RAMLOG_COPIES; i++)
    {
        struct ramlog_head *head = copy_head(i);

        if (i == best)
            continue;

        /* Not valid while it is being written */
        head->magic = 0;
        if (best < 0)
        {
            head->length = 0;
            head->checksum = 5381;
        }
        else
        {
            memcpy(copy_text(i), copy_text(best), copy_head(best)->length);
            head->length = copy_head(best)->length;
            head->checksum = copy_head(best)->checksum;
        }
        head->magic = RAMLOG_MAGIC;
    }
}

volatile uint32_t ramlog_total;
#ifdef YPR0N_DEBUG
#define TAIL_COPY   (RAMLOG_COPIES - 1)
static int tail_from = -1;          /* length of that copy without it */
static uint32_t tail_sum;

/* Interrupts are off */
static void drop_tail(void)
{
    struct ramlog_head *head = copy_head(TAIL_COPY);

    if (tail_from < 0)
        return;
    head->magic = 0;
    head->length = tail_from;
    head->checksum = tail_sum;
    head->magic = RAMLOG_MAGIC;
    tail_from = -1;
}

void ramlog_tail(const char *text, int len, uint32_t sum, uint32_t power)
{
    struct ramlog_head *head = copy_head(TAIL_COPY);
    int oldlevel = disable_irq_save();

    drop_tail();
    int length = head->length;
    if (head->magic == RAMLOG_MAGIC && length >= 0 &&
        length + len <= RAMLOG_TEXT_SIZE)
    {
        tail_from = length;
        tail_sum = head->checksum;
        head->magic = 0;
        memcpy(copy_text(TAIL_COPY) + length, text, len);
        head->length = length + len;
        head->checksum = tail_sum * power + sum;
        head->magic = RAMLOG_MAGIC;
    }
    restore_irq(oldlevel);
}
#endif

#ifdef YPR0N_DEBUG
static uint32_t dropped;        /* bytes, in all */

int ramlog_since(uint32_t *from, char *buf, int size)
{
    int oldlevel = disable_irq_save();
    const struct ramlog_head *head = copy_head(0);      /* without the tail */
    int len = 0;

    if (head->magic == RAMLOG_MAGIC && head->length <= RAMLOG_TEXT_SIZE)
    {
        const uint32_t end = dropped + head->length;
        if (*from < dropped || *from > end)
            *from = dropped;
        len = MIN(size, (int)(end - *from));
        memcpy(buf, copy_text(0) + (*from - dropped), len);
        *from += len;
    }
    restore_irq(oldlevel);
    return len;
}
#endif

void ramlog_write(const char *text, int len)
{
    if (len <= 0)
        return;
    if (len > RAMLOG_TEXT_SIZE / 2) /* the end of it matters most */
    {
        text += len - RAMLOG_TEXT_SIZE / 2;
        len = RAMLOG_TEXT_SIZE / 2;
    }

    int oldlevel = disable_irq_save();
    ramlog_total += len;
#ifdef YPR0N_DEBUG
    drop_tail();
#endif

    /* One copy after the other, so that a reset in between leaves two good */
    for (int i = 0; i < RAMLOG_COPIES; i++)
    {
        struct ramlog_head *head = copy_head(i);
        char *old = copy_text(i);
        int length = head->length;

        if (head->magic != RAMLOG_MAGIC || length < 0 ||
            length > RAMLOG_TEXT_SIZE)
        {
            head->length = length = 0;
            head->checksum = 5381;
            head->magic = RAMLOG_MAGIC;
        }

        if (length + len > RAMLOG_FULL)
        {
            /* Drop a quarter or more, up to the end of a line */
            int drop = MAX(length + len - RAMLOG_FULL,
                           RAMLOG_TEXT_SIZE / 4);
            while (drop < length && old[drop - 1] != '\n')
                drop++;
            head->magic = 0;
#ifdef YPR0N_DEBUG
            dropped += i == 0 ? MIN(drop, length) : 0;
#endif
            length = MAX(length - drop, 0);
            memmove(old, old + drop, length);
            head->length = length;
            head->checksum = checksum_add(5381, old, length);
            head->magic = RAMLOG_MAGIC;
        }

        memcpy(old + length, text, len);
        uint32_t sum = checksum_add(head->checksum, text, len);
        head->length = length + len;
        head->checksum = sum;
    }

    restore_irq(oldlevel);
}

void ramlog_puts(const char *text)
{
    ramlog_write(text, strlen(text));
    ramlog_write("\n", 1);
}

void ramlog_printf(const char *fmt, ...)
{
    char buf[200];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof (buf), fmt, ap);
    va_end(ap);
    ramlog_puts(buf);
}
