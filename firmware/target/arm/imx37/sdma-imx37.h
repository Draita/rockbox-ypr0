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
#ifndef SDMA_IMX37_H
#define SDMA_IMX37_H

/* The same calls as imx31/sdma-imx31.h. Differences for callers:
 * - buf_addr and buf_addr_ext hold physical addresses as numbers
 * - buffer descriptors must be uncached (NOCACHEBSS_ATTR)
 * - functions that wait have a time limit and report failure */

#include <stdbool.h>
#include <stdint.h>
#include "imx37.h"

enum SDMA_PERIPHERAL_TYPE
{
    SDMA_PER_MEMORY,
    SDMA_PER_CSPI,
    SDMA_PER_SSI,
    /* SHP: on the shared bus (0xc00xxxxx). Take ownership in the SPBA first */
    SDMA_PER_SSI_SHP,
    SDMA_PER_SDHC,
    SDMA_PER_CSPI_SHP,
};

enum SDMA_TRANSFER_TYPE
{
    SDMA_TRAN_EMI_2_EMI,
    SDMA_TRAN_PER_2_EMI,
    SDMA_TRAN_EMI_2_PER,
};

/* Request lines, BSP mx37.h */
#define SDMA_REQ_CSPI2_RX   6
#define SDMA_REQ_CSPI2_TX   7
#define SDMA_REQ_CSPI1_RX   8
#define SDMA_REQ_CSPI1_TX   9
#define SDMA_REQ_SDHC1      20
#define SDMA_REQ_SDHC2      21
#define SDMA_REQ_SSI2_RX1   24
#define SDMA_REQ_SSI2_TX1   25
#define SDMA_REQ_CSPI3_RX   38
#define SDMA_REQ_CSPI3_TX   39

#define CH_NUM              32
#define MAX_CH_PRIORITY     7

/* Buffer descriptor status */
#define BD_DONE     0x01    /* set by us, cleared by the SDMA */
#define BD_WRAP     0x02    /* last one, continue with the first */
#define BD_CONT     0x04
#define BD_INTR     0x08
#define BD_RROR     0x10    /* set by the SDMA */
#define BD_EXTD     0x80    /* buf_addr_ext is used, 12 byte descriptor */

/* Buffer descriptor command: size of one transfer */
#define TRANSFER_32BIT      0
#define TRANSFER_8BIT       1
#define TRANSFER_16BIT      2

struct mode_count
{
    uint32_t count   : 16;  /* bytes */
    uint32_t status  :  8;
    uint32_t command :  8;
};

struct buffer_descriptor
{
    volatile struct mode_count mode;
    volatile uint32_t buf_addr;
};

struct buffer_descriptor_extd
{
    struct buffer_descriptor bd;
    volatile uint32_t buf_addr_ext;
};

struct channel_descriptor
{
    unsigned int bd_count;
    void (*callback)(void);     /* in interrupt context, or NULL */
    uint32_t shp_addr;          /* data register of the device */
    unsigned short wml;         /* bytes moved per request */
    unsigned char per_type;
    unsigned char tran_type;
    unsigned char event_id1;
    unsigned char is_setup;
};

/* May be called by every user, only the first call does something. Resets the
 * SDMA, so whatever Linux left running in it is gone. */
bool sdma_init(void);
/* With all channels closed: as before sdma_init(), in reset and its clock as
 * found. False if it doesn't get there. */
bool sdma_close(void);
bool sdma_read_words(uint32_t *buf, uint32_t start, int count);
bool sdma_write_words(const uint32_t *buf, uint32_t start, int count);
void sdma_channel_set_priority(unsigned int channel, unsigned int priority);
bool sdma_channel_reset(unsigned int channel);
void sdma_channel_run(unsigned int channel);
void sdma_channel_pause(unsigned int channel);
bool sdma_channel_stop(unsigned int channel);
bool sdma_channel_wait_nonblocking(unsigned int channel);
bool sdma_channel_init(unsigned int channel, struct channel_descriptor *cd_p,
                       struct buffer_descriptor *base_bd_p);
void sdma_channel_close(unsigned int channel);
bool sdma_channel_is_error(unsigned int channel);

#endif /* SDMA_IMX37_H */
