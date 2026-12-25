/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * What gpSP needs of a C library, for players without an operating system.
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
#include "plugin.h"
#include "tlsf.h"
#include "lib/pluginlib_exit.h"

/* The largest: a 1 MB game is held four times, and a saved state */
static char pool[0x500000];

static void *alloc(size_t size)
{
    static bool ready;
    if (!ready)
        ready = init_memory_pool(sizeof(pool), pool) != (size_t)-1;
    return ready ? tlsf_malloc(size) : NULL;
}

void *malloc(size_t size) { return alloc(size); }
void *realloc(void *p, size_t size) { return p ? tlsf_realloc(p, size) : alloc(size); }
void free(void *p) { if (p) tlsf_free(p); }
void *calloc(size_t n, size_t size)
{
    void *p = alloc(n * size);
    if (p)
        rb->memset(p, 0, n * size);
    return p;
}

/* New code can only run once it is out of the data cache */
void gpsp_cache_sync(void)
{
    rb->commit_discard_idcache();
}

/* The clock has local time. Without localtime() the core converts by itself. */
time_t time(time_t *t)
{
    time_t now = rb->mktime(rb->get_time());
    if (t)
        *t = now;
    return now;
}
struct tm *localtime(const time_t *t) { (void)t; return NULL; }

/* The core would go on at address 0 */
void gpsp_bad_jump(uint32_t pc)
{
    rb->splashf(HZ * 3, "The game went wrong at %08lx", (unsigned long)pc);
    exit(PLUGIN_ERROR);
}

/* Only for cheat codes, which rockbox.c does not offer */
int sscanf(const char *str, const char *fmt, ...)
{
    (void)str; (void)fmt;
    return 0;
}

/* Messages nobody can see */
void *stdout;
int printf(const char *fmt, ...) { (void)fmt; return 0; }
int fflush(void *f) { (void)f; return 0; }

#undef strcmp
#undef strcpy
#undef strlen
#undef strrchr
#undef strtol
int strcmp(const char *a, const char *b) { return rb->strcmp(a, b); }
char *strcpy(char *d, const char *s) { return rb->strcpy(d, s); }
size_t strlen(const char *s) { return rb->strlen(s); }
char *strrchr(const char *s, int c) { return rb->strrchr(s, c); }
long strtol(const char *s, char **end, int base) { return rb->strtol(s, end, base); }
