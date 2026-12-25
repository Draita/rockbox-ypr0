/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2010 by Thomas Martitz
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

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "debug.h"
#include "load_code.h"
#ifdef HAVE_LC_CHECKSUM
#include <string.h>
#include "crc32.h"
#endif

/* Whether everything the header asks for lies in the buffer. In this order
 * nothing can wrap around, whatever is in the file. */
static bool lc_header_fits(const struct lc_header *hdr, unsigned char *buf,
                           size_t buf_size, size_t file_size)
{
    uintptr_t load = (uintptr_t)hdr->load_addr;
    uintptr_t end = (uintptr_t)hdr->end_addr;
    uintptr_t start = (uintptr_t)buf;

    if (load < start || load - start >= buf_size)
        return false;

    size_t room = buf_size - (load - start);
    return file_size <= room && end >= load && end - load <= room;
}

#ifdef HAVE_LC_CHECKSUM
/* The build puts a CRC32 behind every plugin, codec and overlay, see
 * tools/addcrc.pl. They run with full rights, so nothing in them may run, or
 * be believed, before it is right. */
const char *lc_error;
static const char damaged[] = "Damaged, or from another build";

static void *lc_verify(unsigned char *addr, size_t size)
{
    const struct lc_header *hdr = (const struct lc_header *)addr;
    uint32_t crc;

    size -= sizeof(crc);
    memcpy(&crc, addr + size, sizeof(crc));
    if (crc_32(addr, size, 0xffffffff) != crc)
    {
        lc_error = damaged;
        return NULL;
    }

    /* Not only .bss: the CRC itself also lies there */
    if (hdr->end_addr > addr + size)
        memset(addr + size, 0, hdr->end_addr - (addr + size));

    commit_discard_idcache();
    lc_error = NULL;
    return addr;
}

/* The file is at the start of the buffer already */
void *lc_open_from_mem(void *addr, size_t blob_size, size_t buf_size)
{
    const struct lc_header *hdr = addr;

    lc_error = damaged;
    if (blob_size < sizeof(*hdr) + sizeof(uint32_t))
        return NULL;
    if ((lc_error = lc_check_type(hdr)) != NULL)
        return NULL;
    if (hdr->load_addr != addr ||
        !lc_header_fits(hdr, addr, buf_size, blob_size))
    {
        lc_error = damaged;
        return NULL;
    }
    return lc_verify(addr, blob_size);
}
#endif /* HAVE_LC_CHECKSUM */

/* load binary blob from disk to memory, returning a handle */
void * lc_open(const char *filename, unsigned char *buf, size_t buf_size)
{
    int fd = open(filename, O_RDONLY);
    ssize_t read_size;
    struct lc_header hdr;
    off_t file_size;
    size_t copy_size;

#ifdef HAVE_LC_CHECKSUM
    lc_error = "File can't be read";
#endif
    if (fd < 0)
    {
        DEBUGF("Could not open file");
        goto error;
    }

#if NUM_CORES > 1
    /* Make sure COP cache is flushed and invalidated before loading */
    {
        int my_core = switch_core(CURRENT_CORE ^ 1);
        switch_core(my_core);
    }
#endif

    /* read the header to obtain the load address */
    read_size = read(fd, &hdr, sizeof(hdr));

    if (read_size != sizeof(hdr))
    {
        DEBUGF("Could not read from file");
        goto error_fd;
    }

#ifdef HAVE_LC_CHECKSUM
    if ((lc_error = lc_check_type(&hdr)) != NULL)
        goto error_fd;
    lc_error = damaged;
#endif

    file_size = ffilesize(fd);
    if (file_size < (off_t)sizeof(hdr) ||
        !lc_header_fits(&hdr, buf, buf_size, file_size))
    {
        DEBUGF("Binary doesn't fit into memory");
        goto error_fd;
    }

    /* hdr.end_addr points to the end of the bss section,
     * but there might be idata/icode behind that so the bytes to copy
     * can be larger */
    copy_size = MAX((size_t)file_size, (size_t)(hdr.end_addr - hdr.load_addr));

    /* go back to beginning to load the whole thing (incl. header) */
    if (lseek(fd, 0, SEEK_SET) < 0)
    {
        DEBUGF("lseek failed");
        goto error_fd;
    }

    /* the header has the addresses where the code is linked at */
    read_size = read(fd, hdr.load_addr, copy_size);
    close(fd);

    if (read_size < file_size)
    {
        DEBUGF("Could not read from file");
        goto error;
    }

#ifdef HAVE_LC_CHECKSUM
    /* The header was read twice, only the first one has been checked */
    if (file_size < (off_t)(sizeof(hdr) + sizeof(uint32_t)) ||
        memcmp(&hdr, hdr.load_addr, sizeof(hdr)))
        goto error;
    return lc_verify(hdr.load_addr, file_size);
#endif

    /* commit dcache and discard icache */
    commit_discard_idcache();
    /* return a pointer the header, reused by lc_get_header() */
    return hdr.load_addr;

error_fd:
    close(fd);
error:
    return NULL;
}
