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
/* Starts a native image from the running Linux: a device that takes the image
 * (R0N_LOAD) and hands the player over to it (R0N_GO), see nativeboot.c. The
 * last part, without caches and MMU, is in handover.S. */

#include "kmod.h"
#include "r0native.h"
#include "handover.h"
#include "../../../firmware/target/arm/imx37/ypr0n/loader-info.h"
#include "../../../firmware/target/arm/imx37/ypr0n/ramlog.h"

struct file;
struct inode;

struct file_operations  /* 108 bytes */
{
    struct module *owner;
    u32 pad1[7];
    int (*ioctl)(struct inode *, struct file *, unsigned int, unsigned long);
    u32 pad2[3];
    int (*open)(struct inode *, struct file *);
    u32 pad3;
    int (*release)(struct inode *, struct file *);
    u32 pad4[12];
};
_Static_assert(sizeof (struct file_operations) == 108, "file_operations");

unsigned long __get_free_pages(u32 flags, u32 order);
void free_pages(unsigned long addr, u32 order);
unsigned long __copy_from_user(void *to, const void *from, unsigned long n);
int register_chrdev(u32 major, const char *name,
                    const struct file_operations *fops);
int unregister_chrdev(u32 major, const char *name);
void dma_cache_maint(const void *start, unsigned long size, int direction);
u32 crc32_le(u32 crc, const u8 *p, unsigned long len);
void *memset(void *p, int c, unsigned long n);
void mxc_wd_reset(void);

#define GFP             0x12d0      /* GFP_KERNEL, NOWARN, NORETRY */
#define DMA_TO_DEVICE   1
#define USER_END        0xbf000000u

#define WDOG(o)         (*(volatile u16 *)(0xfc098000 + (o)))   /* 0xc3f98000 */
#define CCGR2           (*(volatile u32 *)0xfc28c090)           /* 0xe3f8c090 */
#define CCGR5           (*(volatile u32 *)0xfc28c09c)
/* As mxc_wd_init c002efac: no output signal, continues in wait and stop mode */
#define WCR_VALUE(s)    ((s) << 9 | 0x76)
#define WCR_WDE         4

static const struct kernel_word words[] =
{
    /* the registers above are mapped there */
    { 0xc002f008, 0xe59fc034 }, /* mxc_wd_reset: ldr ip, =WDOG */
    { 0xc002f044, 0xfc098000 },
    { 0xc0023b40, 0xfc28c000 }, /* mxc_cpu_lp_set: CCM */
    /* RAM starts at 0x40000000, sections have the flags used below */
    { 0xc0021514, 0x00000c02 }, /* setup_mm_for_reboot */
    { 0xc00214e8, 0xe884000c },
    { 0xc001f634, 0xe2840102 }, /* dma_cache_maint: virt to phys */
};

static int major;
static int in_use;          /* one user at a time */
static u8 *block;           /* code, struct handover, list */
static u32 *spare;          /* pages that are in the way, linked */
static int ready;
static u32 timeout;

static int in_target(u32 phys, u32 len)
{
    u32 end = phys + len;

    return (phys < R0N_IMAGE_ADDR + R0N_IMAGE_MAX && end > LOADER_INFO_ADDR) ||
           (phys < RAMLOG_ADDR + RAMLOG_AREA_SIZE && end > RAMLOG_ADDR);
}

/* Memory that the copying won't overwrite */
static void *get_block(u32 order)
{
    for (;;)
    {
        u32 *p = (u32 *)__get_free_pages(GFP, order);

        if (!p || !in_target(virt_to_phys(p), PAGE_SIZE << order))
            return p;
        p[0] = (u32)spare;
        p[1] = order;
        spare = p;
    }
}

static void free_spare(void)
{
    while (spare)
    {
        u32 *p = spare;

        spare = (u32 *)p[0];
        free_pages((unsigned long)p, p[1]);
    }
}

static void unload(void)
{
    ready = 0;
    if (block)
    {
        const struct handover *ho = (void *)(block + HO_ARGS);
        const struct ho_page *list = (void *)(block + HO_LIST);

        for (u32 i = 0; i < ho->pages; i++)
            free_pages((unsigned long)phys_to_virt(list[i].src), 0);
        free_pages((unsigned long)block, HO_ORDER);
        block = 0;
    }
    free_spare();
}

/* One more page to copy */
static void *add_page(u32 dst)
{
    struct handover *ho = (void *)(block + HO_ARGS);
    struct ho_page *list = (void *)(block + HO_LIST);
    void *p;

    if (ho->pages == HO_LIST_MAX || !(p = get_block(0)))
        return 0;
    memset(p, 0, PAGE_SIZE);
    list[ho->pages].src = virt_to_phys(p);
    list[ho->pages++].dst = dst;
    return p;
}

static int from_user(void *to, const void *from, u32 n)
{
    if ((u32)from >= USER_END || n > USER_END - (u32)from ||
        __copy_from_user(to, from, n))
        return -EFAULT;
    return 0;
}

/* A log with one text, in the format of ramlog.h */
static int add_log(const struct r0n_load *req)
{
    struct ramlog_head *head = add_page(RAMLOG_ADDR);
    u32 sum = 5381;
    u8 *text;

    if (!head)
        return -ENOMEM;
    text = (u8 *)(head + 1);
    if (from_user(text, req->log, req->log_len))
        return -EFAULT;
    for (u32 i = 0; i < req->log_len; i++)
        sum = sum * 33 + text[i];
    head->magic = RAMLOG_MAGIC;
    head->length = req->log_len;
    head->checksum = sum;
    for (u32 c = 1; c < RAMLOG_COPIES; c++)
    {
        u32 *copy = add_page(RAMLOG_ADDR + c * RAMLOG_COPY_SIZE);

        if (!copy)
            return -ENOMEM;
        for (u32 i = 0; i < PAGE_SIZE / 4; i++)
            copy[i] = ((u32 *)head)[i];
    }
    return 0;
}

static int load(const struct r0n_load *user)
{
    struct loader_info *info;
    struct handover *ho;
    struct r0n_load req;
    u32 crc = ~0u, sum = 0, fb_len;
    int ret;

    unload();
    ret = from_user(&req, user, sizeof req);
    if (ret)
        return ret;
    if (req.struct_size != sizeof req ||
        req.info_version != LOADER_INFO_VERSION)
        return -EINVAL;
    fb_len = req.fb_stride * 320;
    if (req.size < 32 || req.size > R0N_IMAGE_MAX || req.log_len > R0N_LOG_MAX ||
        req.timeout < 10 || req.timeout > 127 || req.fb_stride > 4096)
        return -EINVAL;
    /* the screen must be readable after the copying */
    if (req.fb_addr && (req.fb_addr < 0x40000000 ||
        req.fb_addr > 0x44000000 - fb_len || in_target(req.fb_addr, fb_len)))
        return -EINVAL;
    timeout = req.timeout;

    block = get_block(HO_ORDER);
    if (!block)
        return -ENOMEM;
    memset(block, 0, PAGE_SIZE << HO_ORDER);
    ho = (void *)(block + HO_ARGS);
    for (u32 i = 0; i < (u32)(handover_end - handover_start) / 4; i++)
        ((u32 *)block)[i] = ((const u32 *)handover_start)[i];

    for (u32 done = 0; done < req.size; done += PAGE_SIZE)
    {
        u32 n = req.size - done < PAGE_SIZE ? req.size - done : PAGE_SIZE;
        u8 *p = add_page(R0N_IMAGE_ADDR + done);

        if (!p)
            return -ENOMEM;
        if (from_user(p, (const u8 *)req.image + done, n))
            return -EFAULT;
        crc = crc32_le(crc, p, n);
    }
    if (~crc != req.crc)
        return -EINVAL;
    info = add_page(LOADER_INFO_ADDR);
    if (!info)
        return -ENOMEM;
    info->magic = LOADER_INFO_MAGIC;
    info->version = LOADER_INFO_VERSION;
    info->stage = req.stage;
    info->battery_mv = req.battery_mv;
    info->fb_addr = req.fb_addr;
    info->flags = req.flags | LOADER_FLAG_WDT;
    info->fb_stride = req.fb_stride;
    info->fb_bpp = req.fb_bpp;
    info->pmu_version = req.pmu_version;
    ret = add_log(&req);
    if (ret)
        return ret;

    /* handover.S calculates the same from the destination pages */
    for (u32 i = 0; i < ho->pages; i++)
    {
        const struct ho_page *list = (void *)(block + HO_LIST);
        const u32 *p = phys_to_virt(list[i].src);

        for (u32 j = 0; j < PAGE_SIZE / 4; j++)
            sum = p[j] + (sum >> 31 | sum << 1);
    }
    ho->sum = sum;
    ready = 1;
    printk("<6>r0native: %u bytes in %u pages, block at %08x\n", req.size,
           ho->pages, virt_to_phys(block));
    return 0;
}

/* Straight to RAM, for nativelog */
static void write_ram(u32 phys, u32 value)
{
    u32 *p = phys_to_virt(phys);

    *p = value;
    dma_cache_maint(p, sizeof *p, DMA_TO_DEVICE);
}

static int go(void)
{
    struct handover *ho = (void *)(block + HO_ARGS);
    u32 phys = virt_to_phys(block), cpsr, ttbr, *entry;

    if (!ready)
        return -EINVAL;
    /* Our own page table must survive the first write_ram() */
    __asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(ttbr));
    ttbr &= ~0x3fffu;
    if (ttbr + 0x4000 > RAMLOG_ADDR && ttbr < RAMLOG_ADDR + RAMLOG_AREA_SIZE)
        return -EFAULT;
    __asm__ volatile("mrs %0, cpsr\n cpsid if" : "=r"(cpsr) : : "memory");

    /* DMA controllers can only be touched while they have a clock:
     * sdma_ahb_clk; esdhc_clk and esdhc_ipg_clk of the first one */
    ho->flags = ((CCGR5 & 3) == 3 ? HO_SDMA_ON : 0) |
                ((CCGR2 >> 26 & 15) == 15 ? HO_ESDHC1_ON : 0);

    WDOG(0) = WCR_VALUE(timeout);
    WDOG(2) = 0x5555;
    WDOG(2) = 0xaaaa;
    /* The last way back, and only if the watchdog didn't start: it can't be
     * stopped */
    if (!(WDOG(0) & WCR_WDE))
    {
        __asm__ volatile("msr cpsr_c, %0" : : "r"(cpsr) : "memory");
        return -EIO;
    }

    /* Linux won't need its memory any more. The log of an earlier image must
     * not look like one of this image if it hangs from here on. */
    for (u32 c = 0; c < RAMLOG_COPIES; c++)
        write_ram(RAMLOG_ADDR + c * RAMLOG_COPY_SIZE, 0);
    write_ram(LOADER_STATE_ADDR, LOADER_STATE_LEAVE);

    /* The block is read uncached from now on. This doesn't sleep and leaves
     * interrupts off, see l2x0_clean_range and preempt_schedule. */
    dma_cache_maint(block, PAGE_SIZE << HO_ORDER, DMA_TO_DEVICE);

    /* Map the block 1:1 in the page table of this process, as
     * setup_mm_for_reboot does. Its 1 MB is user space, this process won't
     * run again. */
    entry = (u32 *)phys_to_virt(ttbr) + (phys >> 20);
    *entry = (phys & 0xfff00000) | 0xc02;
    dma_cache_maint(entry, sizeof *entry, DMA_TO_DEVICE);
    __asm__ volatile(
        "mcr p15, 0, %0, c7, c10, 4\n"
        "mcr p15, 0, %0, c8, c7, 0\n"   /* TLB */
        "mcr p15, 0, %0, c7, c10, 4\n"
        "mcr p15, 0, %0, c7, c5, 0\n"   /* I cache, see v6_icache_inval_all */
        "mcr p15, 0, %0, c7, c5, 0\n"
        "mcr p15, 0, %0, c7, c5, 0\n"
        "mcr p15, 0, %0, c7, c5, 0\n"
        ".rept 11\n nop\n .endr\n"
        "mcr p15, 0, %0, c7, c5, 6\n"
        "mcr p15, 0, %0, c7, c5, 4\n"
        "mov r0, %1\n"
        "bx  r0\n"
        : : "r"(0), "r"(phys) : "r0", "memory");
    __builtin_unreachable();
}

static int dev_ioctl(struct inode *inode, struct file *file, unsigned int cmd,
                     unsigned long arg)
{
    int ret;

    (void)inode;
    (void)file;
    switch (cmd)
    {
    case R0N_LOAD:
        ret = load((const struct r0n_load *)arg);
        if (ret)
            unload();
        return ret;
    case R0N_GO:
        return go();
    }
    return -ENOTTY;
}

static int dev_open(struct inode *inode, struct file *file)
{
    (void)inode;
    (void)file;
    return __sync_lock_test_and_set(&in_use, 1) ? -EBUSY : 0;
}

static int dev_release(struct inode *inode, struct file *file)
{
    (void)inode;
    (void)file;
    unload();
    __sync_lock_release(&in_use);
    return 0;
}

static const struct file_operations fops =
{
    .owner = &__this_module,
    .ioctl = dev_ioctl,
    .open = dev_open,
    .release = dev_release,
};

static int r0native_init(void)
{
    if (!kernel_ok(words, sizeof words / sizeof *words) ||
        (u32)mxc_wd_reset != 0xc002effc ||
        handover_end - handover_start > HO_ARGS)
        return -ENODEV;
    major = register_chrdev(0, R0N_DEVICE, &fops);
    return major < 0 ? major : 0;
}

static void r0native_exit(void)
{
    unregister_chrdev(major, R0N_DEVICE);
}

MODULE(R0N_DEVICE, r0native_init, r0native_exit, "Starts a native image");
