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
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "ascodec.h"
#include "ascodec-target.h"
#include "i2c-imx37.h"
#include "loader-info.h"
#include "ramlog.h"

/* Selects the sub-register behind 0x17 to 0x1b */
#define PMU_SELECT      0x1c
#define PMU_SELECT_GATE (1 << 3)

unsigned int pmu_refused;

static struct mutex pmu_mtx;
static int read_reg(int reg);

/* Whether it really is the AS3543 that answers. Until that is known nothing
 * is written: on the wrong bus the values would end up in something else. */
static bool identified;
int pmu_id = -1, pmu_id_expected = -1;

void ascodec_init(void)
{
    mutex_init(&pmu_mtx);

    /* Register 0x20 has the design version and never changes. The loader read
     * it under Linux, through Samsung's driver: only the same chip on the same
     * bus gives the same value here, twice. */
    const struct loader_info *info = loader_info_get();
    pmu_id_expected = info && info->pmu_version & LOADER_PMU_KNOWN ?
                      (int)(info->pmu_version & 0xff) : -1;
#ifdef YPR0N_MENU
    if (!info)  /* started before Linux: what this player's chip has */
        pmu_id_expected = 0x61;
#endif
    pmu_id = read_reg(AS3514_SYSTEM);
    identified = pmu_id >= 0 && pmu_id == pmu_id_expected &&
                 read_reg(AS3514_SYSTEM) == pmu_id;
    if (!identified)
        ramlog_printf("PMU: register 20 is %d, the loader had %d: no writes",
                      pmu_id, pmu_id_expected);
}

bool pmu_identified(void)
{
    return identified;
}

void ascodec_close(void)
{
}

/* For several accesses that belong together. The owner may lock again. */
void ascodec_lock(void)
{
    mutex_lock(&pmu_mtx);
}

void ascodec_unlock(void)
{
    mutex_unlock(&pmu_mtx);
}

static bool has_subs(int reg)
{
    return reg >= 0x17 && reg <= 0x1b;
}

static bool address_ok(int reg, int sub)
{
    return reg >= 0 && reg < 0x40 && reg != PMU_SELECT &&
           (has_subs(reg) ? sub >= 1 && sub <= 7 : sub == 0);
}

static int read_reg(int reg)
{
    uint8_t value;
    int rc = i2c_read_pmu(reg, &value, 1);
    return rc < 0 ? rc : value;
}

/* Returns the old gate bit, or an error */
static int select_sub(int sub)
{
    int old = read_reg(PMU_SELECT);
    if (old < 0)
        return old;
    old &= PMU_SELECT_GATE;
    int rc = i2c_write_pmu(PMU_SELECT, sub | old);
    return rc < 0 ? rc : old;
}

int pmu_read(int reg, int sub)
{
    /* Reading a sub-register writes the selector */
    if (!address_ok(reg, sub) || (has_subs(reg) && !identified))
        return PMU_REFUSED;

    ascodec_lock();
    int rc = has_subs(reg) ? select_sub(sub) : 0;
    if (rc >= 0)
        rc = read_reg(reg);
    ascodec_unlock();

    return rc;
}

/* The steps for the sub-registers are those of as3543_write_subreg (kernel
 * 0xc0141ad4) and MBoot 0x122cc */
int pmu_write(int reg, int sub, int value)
{
    /* The codec's supply only on the chip version it was seen on. `identified`:
     * read twice. */
    if (!identified || !address_ok(reg, sub) ||
        (reg == 0x18 && pmu_id != 0x61) ||
        !pmu_write_allowed(reg, sub, value))
    {
        /* Not every time, a loop could push everything else out of the log */
        if (pmu_refused++ < 50)
            ramlog_printf("PMU: refused %02x.%d = %02x", reg, sub, value);
        return PMU_REFUSED;
    }

    ascodec_lock();
    int gate = has_subs(reg) ? select_sub(sub) : 0;
    int rc = gate;
    if (rc >= 0)
        rc = i2c_write_pmu(reg, value);
    if (rc >= 0 && has_subs(reg) && !gate)
        rc = i2c_write_pmu(PMU_SELECT, sub | PMU_SELECT_GATE);
    ascodec_unlock();

    if (rc < 0)
        ramlog_printf("PMU: error %d writing %02x.%d", rc, reg, sub);
    return rc < 0 ? rc : 0;
}

/** Rockbox's names for the same **/

void ascodec_write(unsigned int index, unsigned int value)
{
    pmu_write(index, 0, value);
}

int ascodec_read(unsigned int index)
{
    int value = pmu_read(index, 0);
    return value < 0 ? -1 : value;
}

void ascodec_write_pmu(unsigned int index, unsigned int subreg,
                       unsigned int value)
{
    pmu_write(index, subreg, value);
}

int ascodec_read_pmu(unsigned int index, unsigned int subreg)
{
    int value = pmu_read(index, subreg);
    return value < 0 ? -1 : value;
}

/* One by one, as Linux does */
void ascodec_readbytes(unsigned int index, unsigned int len,
                       unsigned char *data)
{
    for (unsigned int i = 0; i < len; i++)
        data[i] = ascodec_read(index + i);
}

void ascodec_wait_adc_finished(void)
{
    /* Linux reads at once, which gives the previous value now and then. The
     * AS3514 family takes well under a millisecond. */
    udelay(500);
}

bool ascodec_chg_status(void)
{
    int value = ascodec_read(AS3514_IRQ_ENRD0);
    return value >= 0 && (value & CHG_STATUS);
}

bool ascodec_endofch(void)
{
    int value = ascodec_read(AS3514_IRQ_ENRD0);
    return value >= 0 && (value & CHG_ENDOFCH);
}

/* Only for the debug screen. There is no function to change it. */
int ascodec_read_charger(void)
{
    return ascodec_read_pmu(AS3543_CHARGER, 1);
}
