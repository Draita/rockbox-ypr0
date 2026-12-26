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
#ifndef TZIC_IMX37_H
#define TZIC_IMX37_H

/* Among interrupts that are pending together the lowest prio runs first */
#define INT_PRIO_HIGH       0
#define INT_PRIO_DEFAULT    8
#define INT_PRIO_LOW        15

/* All interrupts off, no handlers */
void tzic_init(void);
/* fn is a normal function, called in IRQ mode with interrupts off. It must
 * clear the cause in the device. */
void tzic_enable_int(int irq, int prio, void (*fn)(void));
void tzic_disable_int(int irq);

#endif /* TZIC_IMX37_H */
