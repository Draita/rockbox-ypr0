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
/* The little that a module for the player's own kernel needs. Its source is
 * not available: 2.6.24-R0-LightROM, gcc 4.2.3, preempt, ARMv6. The layouts
 * come from the debug information in the player's own r0DMA.ko. Exported
 * functions are used by name; everything else is checked by kernel_ok(). */
#ifndef KMOD_H
#define KMOD_H

typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define EIO     5
#define ENOMEM  12
#define EFAULT  14
#define EBUSY   16
#define ENODEV  19
#define EINVAL  22
#define ENOTTY  25
#define EPERM   1

/* RAM is mapped 1:1 from 0xc0000000 */
#define virt_to_phys(p) ((u32)(p) - 0x80000000u)
#define phys_to_virt(p) ((void *)((u32)(p) + 0x80000000u))
#define PAGE_SIZE       4096u

/* struct module: 352 bytes, init at 200, exit at 300 */
struct module
{
    u32 state, list[2];
    char name[60];
    u8 pad1[200 - 72];
    int (*init)(void);
    u8 pad2[300 - 204];
    void (*exit)(void);
    u8 pad3[352 - 304];
};
_Static_assert(sizeof (struct module) == 352, "struct module");
_Static_assert(__builtin_offsetof(struct module, init) == 200, "init");
_Static_assert(__builtin_offsetof(struct module, exit) == 300, "exit");
extern struct module __this_module;

/* Only the text behind the first space of vermagic is compared by the kernel
 * (c006280c). Without __versions it only marks itself as tainted, as for
 * r0GPIO.ko and r0Btn.ko. */
#define MODULE(modname, init_fn, exit_fn, descr) \
    struct module __this_module \
        __attribute__((section(".gnu.linkonce.this_module"), aligned(32))) = \
        { .name = modname, .init = init_fn, .exit = exit_fn }; \
    static const char modinfo[] \
        __attribute__((section(".modinfo"), used, aligned(1))) = \
        "license=GPL\0description=" descr "\0depends=\0" \
        "vermagic=2.6.24-R0-LightROM preempt mod_unload ARMv6 "

int printk(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* An instruction or constant that must be at this address */
struct kernel_word { u32 addr, value; };

/* The addresses are in the kernel's own code, which is readable on any
 * kernel that maps its RAM at 0xc0000000 */
static inline int kernel_ok(const struct kernel_word *w, int n)
{
    for (; n; n--, w++)
        if (*(volatile u32 *)w->addr != w->value)
        {
            printk("<3>%s: not the right kernel: %08x is %08x\n",
                   __this_module.name, w->addr, *(volatile u32 *)w->addr);
            return 0;
        }
    return 1;
}

#endif /* KMOD_H */
