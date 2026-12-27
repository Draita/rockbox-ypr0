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
#ifndef IMX37_H
#define IMX37_H

/* Freescale i.MX37. Addresses, interrupt numbers and clock gates as in
 * Freescale's Linux 2.6.24 BSP (mx37.h, crm_regs.h, clock.c, mx37_pins.h).
 *
 * The internal flash controller is only here and mapped (mmu-imx37.c) in a build
 * with YPR0N_FLASH_READ: only nfc-imx37.c may touch it, and only to read. */

#ifndef __ASSEMBLER__
#include <stdint.h>
#ifndef REG32
#define REG32(a)    (*(volatile uint32_t *)(uintptr_t)(a))
#endif
#ifndef REG16
#define REG16(a)    (*(volatile uint16_t *)(uintptr_t)(a))
#endif
#endif

/** Memory. Cached and uncached maps, see mmu-imx37.c **/
#define DRAM_BASE           0x40000000 /* physical and cached */
#define DRAM_SIZE           (MEMORYSIZE * 0x100000)
#define NOCACHE_BASE        0x10000000 /* add to a cached address */
#ifdef YPR0N_MENU
/* The start menu (bootloader/ypr0n-menu.c) keeps to 8 MB from here. Below is
 * the image that MBoot loaded, above is memory that belongs to Linux. */
#define IMAGE_BASE          0x41000000
#define IMAGE_MAX_SIZE      0x00200000
#define LOAD_BASE           0x41200000 /* files from the card */
#define LOAD_MAX            0x00400000
#define VECTORS_BASE        0x41700000 /* mapped at 0 */
/* The card guard's memory while the USB Drive runs (bootloader/recovery/usb.c).
 * Behind the image and its .bss (boot.lds asserts it), and over the place where
 * a file from the card is loaded: nothing is loaded while the guard is in use,
 * and the guard is finished before the next load (usb_drive_stop()). Below the
 * frame buffer (UNCACHED_TOP), the vectors and the page tables. */
#define GUARD_HEAP_BASE     0x41100000
#define GUARD_HEAP_END      0x41500000
#else
#define IMAGE_BASE          0x40008000 /* where MBoot and our loader start us */
#define IMAGE_MAX_SIZE      0x00400000
#define VECTORS_BASE        DRAM_BASE
#endif

/* For mmu-armv6.S: the cached map is one to one, this changes nothing */
#define CSD0_BASE_ADDR      DRAM_BASE

/* Not ours: the RAM log and what the loader leaves there (loader-info.h). It
 * is only accessed uncached. Image and .bss stay below, the audio buffer
 * starts above. */
#ifdef YPR0N_MENU
#define RESERVED_START      LOAD_BASE /* the end of image and .bss */
#else
#define RESERVED_START      0x40410000
#define RESERVED_END        0x40420000
#endif

/* The last megabyte is only mapped uncached, at its physical address */
#ifdef YPR0N_MENU
#define UNCACHED_TOP        0x41600000
#define TTB_BASE_ADDR       0x41704000 /* 16 kB, followed by the small tables */
#define TTB_L2_BASE_ADDR    0x41708000
#else
#define UNCACHED_TOP        0x43f00000
#define TTB_BASE_ADDR       0x43fe8000 /* 16 kB, followed by the small tables */
#define TTB_L2_BASE_ADDR    0x43fec000
#endif
#define FRAME_BASE          UNCACHED_TOP
#define FRAME_AREA_SIZE     0x000e0000 /* for the screen driver */
#define TTB_SIZE            0x4000

#define IRAM_BASE_ADDR      0x10000000
#define IRAM_SIZE           0x12000

#define CACHEALIGN_BITS     5
#define CACHEALIGN_SIZE     32

/** Blocks **/
#define IPU_CTRL_BASE_ADDR  0x80000000
#define IPU_REG_BASE_ADDR   0x9e000000 /* registers and, at + 0x1000000, memories */
#define L2CC_BASE_ADDR      0xb0000000
#define PLATFORM_BASE_ADDR  0xb0400000
#define ARM1176_BASE_ADDR   0xb0404000
#define TZIC_BASE_ADDR      0xb0800000

#define SPBA0_BASE_ADDR     0xc0000000
#define SDHC1_BASE_ADDR     0xc0004000
#define SDHC2_BASE_ADDR     0xc0008000
#define UART3_BASE_ADDR     0xc000c000
#define CSPI2_BASE_ADDR     0xc0010000
#define SSI2_BASE_ADDR      0xc0014000
#define SDHC3_BASE_ADDR     0xc0020000
#define SPBA_CTRL_BASE_ADDR 0xc003c000

#define AIPS1_BASE_ADDR     0xc3f00000
#define GPIO1_BASE_ADDR     0xc3f84000
#define GPIO2_BASE_ADDR     0xc3f88000
#define GPIO3_BASE_ADDR     0xc3f8c000
#define WDOG1_BASE_ADDR     0xc3f98000
#define GPT1_BASE_ADDR      0xc3fa0000
#define SRTC_BASE_ADDR      0xc3fa4000
#define IOMUXC_BASE_ADDR    0xc3fa8000
#define IIM_BASE_ADDR       0xc3fac000 /* fuses, not mapped */
#define SDMA_BASE_ADDR      0xc3fb4000
#define OTG_BASE_ADDR       0xc3fd4000

#define AIPS2_BASE_ADDR     0xe3f00000
#define PLL1_BASE_ADDR      0xe3f80000 /* PLLs are mapped read only */
#define PLL2_BASE_ADDR      0xe3f84000
#define PLL3_BASE_ADDR      0xe3f88000
#define CCM_BASE_ADDR       0xe3f8c000
#define GPC_BASE_ADDR       0xe3f90000
#define SRC_BASE_ADDR       0xe3f94000
#define EPIT1_BASE_ADDR     0xe3f98000
#define EPIT2_BASE_ADDR     0xe3f9c000
#define PWM_BASE_ADDR       0xe3fa0000
#define CSPI3_BASE_ADDR     0xe3fa8000
#define CSPI1_BASE_ADDR     0xe3fac000
#define UART1_BASE_ADDR     0xe3fb0000
#define UART2_BASE_ADDR     0xe3fbc000
#define I2C3_BASE_ADDR      0xe3fc0000
#define I2C2_BASE_ADDR      0xe3fc4000
#define I2C1_BASE_ADDR      0xe3fc8000
#define SSI1_BASE_ADDR      0xe3fcc000
#define AUDMUX_BASE_ADDR    0xe3fd0000
#define M4IF_BASE_ADDR      0xe3fd8000 /* not mapped */
#define ESDCTL_BASE_ADDR    0xe3fd9000 /* mapped read only */
#ifdef YPR0N_FLASH_READ
#define NFC_AXI_BASE_ADDR   0x7fff0000 /* page buffer and commands */
#define NFC_IP_BASE_ADDR    0xe3fdb000 /* settings, */
#define NFC_IP_MAP_ADDR     0x7fff2000 /* only there: see mmu_flash_open() */
#endif

/** Interrupts (TZIC) **/
#define INT_SDHC1           1
#define INT_SDHC2           2
#define INT_SDHC3           3
#define INT_SDMA            6
#define INT_IOMUX           7
#define INT_IPU_ERR         10
#define INT_IPU_SYN         11
#define INT_USB_OTG         18
#define INT_SRTC_NTZ        24
#define INT_SRTC_TZ         25
#define INT_SSI1            29
#define INT_SSI2            30
#define INT_UART1           31
#define INT_UART2           32
#define INT_UART3           33
#define INT_CSPI1           36
#define INT_CSPI2           37
#define INT_CSPI3           38
#define INT_GPT             39
#define INT_EPIT1           40
#define INT_EPIT2           41
#define INT_GPIO1_LOW       50
#define INT_GPIO1_HIGH      51
#define INT_GPIO2_LOW       52
#define INT_GPIO2_HIGH      53
#define INT_GPIO3_LOW       54
#define INT_GPIO3_HIGH      55
#define INT_WDOG1           58
#define INT_I2C1            62
#define INT_I2C2            63
#define INT_I2C3            64
#define TZIC_NUM_INTS       128

/* The GPT counts microseconds, see kernel-imx37.c */
#define TIMER_FREQ          1000000
#define HAVE_DBG_PORTS
#define GPTCNT              REG32(GPT1_BASE_ADDR + 0x24)

/** L2 cache: an L210, as in the i.MX31 **/
#define L2_CACHE_LINE_SIZE          32
#define L2_CACHE_CTL_REG            0x100
#define L2_CACHE_AUX_CTL_REG        0x104
#define L2_CACHE_SYNC_REG           0x730
#define L2_CACHE_INV_LINE_REG       0x770
#define L2_CACHE_INV_WAY_REG        0x77c
#define L2_CACHE_CLEAN_LINE_REG     0x7b0
#define L2_CACHE_CLEAN_WAY_REG      0x7bc
#define L2_CACHE_CLEAN_INV_LINE_REG 0x7f0
#define L2_CACHE_CLEAN_INV_WAY_REG  0x7fc

/** USB, for usb-drv-arc.c **/
#define USB_BASE            OTG_BASE_ADDR
#define USB_NUM_ENDPOINTS   3 /* what storage needs; usb-ypr0n.c asks the core */
/* Lists that the core reads and writes itself: in uncached RAM, as it sees
 * neither L1 nor L2. It gets physical addresses. */
#define USB_QHARRAY_ATTR    __attribute__((section(".ncbss"),nocommon,aligned(2048)))
#define USB_DEVBSS_ATTR     __attribute__((section(".ncbss"),nocommon))
#define USB_BUS_ADDR(a)     ((unsigned int)addr_virt_to_phys((unsigned long)(a)))
#define USB_CPU_ADDR(a)     ((a) + NOCACHE_BASE)

/** Pads for iomux_set(). IOMUX_PAD(offset of mux register, offset of pad
 *  control register or 0). The flash and memory bus pads are left out. **/
#define IOMUX_PAD(mux, pad) (((mux) << 16) | (pad))
#define PAD_KEY_ROW0       IOMUX_PAD(0x008, 0x230)
#define PAD_KEY_ROW1       IOMUX_PAD(0x00c, 0x234)
#define PAD_KEY_ROW2       IOMUX_PAD(0x010, 0x238)
#define PAD_KEY_ROW3       IOMUX_PAD(0x014, 0x23c)
#define PAD_KEY_ROW4       IOMUX_PAD(0x018, 0x240)
#define PAD_KEY_ROW5       IOMUX_PAD(0x01c, 0x244)
#define PAD_KEY_ROW6       IOMUX_PAD(0x020, 0x248)
#define PAD_KEY_ROW7       IOMUX_PAD(0x024, 0x24c)
#define PAD_ETM_D0         IOMUX_PAD(0x028, 0x250)
#define PAD_ETM_D1         IOMUX_PAD(0x02c, 0x254)
#define PAD_ETM_D2         IOMUX_PAD(0x030, 0x258)
#define PAD_ETM_D3         IOMUX_PAD(0x034, 0x25c)
#define PAD_ETM_D4         IOMUX_PAD(0x038, 0x260)
#define PAD_ETM_D5         IOMUX_PAD(0x03c, 0x264)
#define PAD_ETM_D6         IOMUX_PAD(0x040, 0x268)
#define PAD_ETM_D7         IOMUX_PAD(0x044, 0x26c)
#define PAD_SD1_CMD        IOMUX_PAD(0x0d4, 0x334)  /* GPIO1_16 is ALT3 */
#define PAD_SD1_CLK        IOMUX_PAD(0x0d8, 0x338)  /* GPIO1_17 is ALT3 */
#define PAD_SD1_DATA0      IOMUX_PAD(0x0dc, 0x33c)  /* GPIO1_18 is ALT3 */
#define PAD_SD1_DATA1      IOMUX_PAD(0x0e0, 0x340)  /* GPIO1_19 is ALT3 */
#define PAD_SD1_DATA2      IOMUX_PAD(0x0e4, 0x344)  /* GPIO1_20 is ALT3 */
#define PAD_SD1_DATA3      IOMUX_PAD(0x0e8, 0x348)  /* GPIO1_21 is ALT3 */
#define PAD_SD2_CMD        IOMUX_PAD(0x0ec, 0x34c)  /* GPIO1_22 is ALT3 */
#define PAD_SD2_CLK        IOMUX_PAD(0x0f0, 0x350)  /* GPIO1_23 is ALT3 */
#define PAD_SD2_DATA0      IOMUX_PAD(0x0f4, 0x354)  /* GPIO1_24 is ALT3 */
#define PAD_SD2_DATA1      IOMUX_PAD(0x0f8, 0x358)  /* GPIO1_25 is ALT3 */
#define PAD_SD2_DATA2      IOMUX_PAD(0x0fc, 0x35c)  /* GPIO1_26 is ALT3 */
#define PAD_SD2_DATA3      IOMUX_PAD(0x100, 0x360)  /* GPIO1_27 is ALT3 */
#define PAD_I2C1_CLK       IOMUX_PAD(0x104, 0x364)  /* GPIO2_12 is ALT4 */
#define PAD_I2C1_DAT       IOMUX_PAD(0x108, 0x368)  /* GPIO2_13 is ALT4 */
#define PAD_AUD3_BB_TXD    IOMUX_PAD(0x10c, 0x36c)  /* GPIO2_14 is ALT4 */
#define PAD_AUD3_BB_RXD    IOMUX_PAD(0x110, 0x370)  /* GPIO2_15 is ALT4 */
#define PAD_AUD3_BB_CK     IOMUX_PAD(0x114, 0x374)  /* GPIO2_16 is ALT4 */
#define PAD_AUD3_BB_FS     IOMUX_PAD(0x118, 0x378)  /* GPIO2_17 is ALT4 */
#define PAD_AUD5_RXFS      IOMUX_PAD(0x11c, 0x37c)  /* GPIO2_18 is ALT4 */
#define PAD_AUD5_RXC       IOMUX_PAD(0x120, 0x380)  /* GPIO2_19 is ALT4 */
#define PAD_AUD5_WB_TXD    IOMUX_PAD(0x124, 0x384)  /* GPIO2_20 is ALT4 */
#define PAD_AUD5_WB_RXD    IOMUX_PAD(0x128, 0x388)  /* GPIO2_21 is ALT4 */
#define PAD_AUD5_WB_CK     IOMUX_PAD(0x12c, 0x38c)  /* GPIO2_22 is ALT4 */
#define PAD_AUD5_WB_FS     IOMUX_PAD(0x130, 0x390)  /* GPIO2_23 is ALT4 */
#define PAD_CSPI1_MOSI     IOMUX_PAD(0x134, 0x394)  /* GPIO3_0 is ALT4 */
#define PAD_CSPI1_MISO     IOMUX_PAD(0x138, 0x398)  /* GPIO3_1 is ALT4 */
#define PAD_CSPI1_SS0      IOMUX_PAD(0x13c, 0x39c)  /* GPIO3_2 is ALT4 */
#define PAD_CSPI1_SS1      IOMUX_PAD(0x140, 0x3a0)  /* GPIO3_3 is ALT4 */
#define PAD_CSPI1_SCLK     IOMUX_PAD(0x144, 0x3a4)  /* GPIO3_4 is ALT4 */
#define PAD_CSPI2_MOSI     IOMUX_PAD(0x148, 0x3a8)  /* GPIO3_5 is ALT4 */
#define PAD_CSPI2_MISO     IOMUX_PAD(0x14c, 0x3ac)  /* GPIO3_6 is ALT4 */
#define PAD_CSPI2_SS0      IOMUX_PAD(0x150, 0x3b0)  /* GPIO3_7 is ALT4 */
#define PAD_CSPI2_SS1      IOMUX_PAD(0x154, 0x3b4)  /* GPIO3_8 is ALT4 */
#define PAD_CSPI2_SCLK     IOMUX_PAD(0x158, 0x3b8)  /* GPIO3_9 is ALT4 */
#define PAD_UART1_RXD      IOMUX_PAD(0x15c, 0x3bc)  /* GPIO2_24 is ALT4 */
#define PAD_UART1_TXD      IOMUX_PAD(0x160, 0x3c0)  /* GPIO2_25 is ALT4 */
#define PAD_UART1_RTS      IOMUX_PAD(0x164, 0x3c4)  /* GPIO2_26 is ALT4 */
#define PAD_UART1_CTS      IOMUX_PAD(0x168, 0x3c8)  /* GPIO2_27 is ALT4 */
#define PAD_UART1_DTR      IOMUX_PAD(0x16c, 0x3cc)  /* GPIO2_28 is ALT4 */
#define PAD_UART1_DSR      IOMUX_PAD(0x170, 0x3d0)  /* GPIO2_29 is ALT4 */
#define PAD_UART1_RI       IOMUX_PAD(0x174, 0x3d4)  /* GPIO2_30 is ALT4 */
#define PAD_UART1_DCD      IOMUX_PAD(0x178, 0x3d8)  /* GPIO2_31 is ALT4 */
#define PAD_OWIRE_LINE     IOMUX_PAD(0x17c, 0x3dc)  /* GPIO1_31 is ALT4 */
#define PAD_DI1_PIN11      IOMUX_PAD(0x184, 0x3e4)  /* GPIO3_10 is ALT4 */
#define PAD_DI1_PIN12      IOMUX_PAD(0x188, 0x3e8)  /* GPIO3_11 is ALT4 */
#define PAD_DI1_PIN13      IOMUX_PAD(0x18c, 0x3ec)  /* GPIO3_12 is ALT4 */
#define PAD_DI1_D0_CS      IOMUX_PAD(0x190, 0x3f0)  /* GPIO3_13 is ALT4 */
#define PAD_DI1_PIN15      IOMUX_PAD(0x194, 0x000)  /* GPIO1_30 is ALT4 */
#define PAD_DISP1_DAT0     IOMUX_PAD(0x198, 0x3f4)
#define PAD_DISP1_DAT1     IOMUX_PAD(0x19c, 0x3f8)
#define PAD_DISP1_DAT2     IOMUX_PAD(0x1a0, 0x3fc)
#define PAD_DISP1_DAT3     IOMUX_PAD(0x1a4, 0x400)
#define PAD_DISP1_DAT4     IOMUX_PAD(0x1a8, 0x404)
#define PAD_DISP1_DAT5     IOMUX_PAD(0x1ac, 0x408)
#define PAD_DISP1_DAT6     IOMUX_PAD(0x1b0, 0x40c)
#define PAD_DISP1_DAT7     IOMUX_PAD(0x1b4, 0x410)
#define PAD_DISP1_DAT8     IOMUX_PAD(0x1b8, 0x414)
#define PAD_DISP1_DAT9     IOMUX_PAD(0x1bc, 0x418)
#define PAD_DISP1_DAT10    IOMUX_PAD(0x1c0, 0x41c)
#define PAD_DISP1_DAT11    IOMUX_PAD(0x1c4, 0x420)
#define PAD_DISP1_DAT12    IOMUX_PAD(0x1c8, 0x424)
#define PAD_DISP1_DAT13    IOMUX_PAD(0x1cc, 0x428)
#define PAD_DISP1_DAT14    IOMUX_PAD(0x1d0, 0x42c)
#define PAD_DISP1_DAT15    IOMUX_PAD(0x1d4, 0x430)
#define PAD_DISP1_DAT16    IOMUX_PAD(0x1d8, 0x434)  /* GPIO1_28 is ALT4 */
#define PAD_DISP1_DAT17    IOMUX_PAD(0x1dc, 0x438)  /* GPIO1_29 is ALT4 */
#define PAD_DISP1_DAT18    IOMUX_PAD(0x1e0, 0x43c)  /* GPIO3_14 is ALT4 */
#define PAD_DISP1_DAT19    IOMUX_PAD(0x1e4, 0x440)  /* GPIO3_15 is ALT4 */
#define PAD_DISP1_DAT20    IOMUX_PAD(0x1e8, 0x444)  /* GPIO3_16 is ALT4 */
#define PAD_DISP1_DAT21    IOMUX_PAD(0x1ec, 0x448)  /* GPIO3_17 is ALT4 */
#define PAD_DISP1_DAT22    IOMUX_PAD(0x1f0, 0x44c)  /* GPIO3_18 is ALT4 */
#define PAD_DISP1_DAT23    IOMUX_PAD(0x1f4, 0x450)  /* GPIO3_18 is ALT4 */
#define PAD_DI1_PIN3       IOMUX_PAD(0x1f8, 0x000)  /* GPIO3_29 is ALT4 */
#define PAD_DISP_CLK       IOMUX_PAD(0x1fc, 0x000)  /* GPIO3_30 is ALT4 */
#define PAD_DI1_PIN2       IOMUX_PAD(0x200, 0x000)  /* GPIO3_31 is ALT4 */
#define PAD_WDOG_RST       IOMUX_PAD(0x20c, 0x464)  /* GPIO3_28 is ALT1 */
#define PAD_GPIO1_0        IOMUX_PAD(0x210, 0x468)  /* GPIO1_0 is ALT0 */
#define PAD_GPIO1_1        IOMUX_PAD(0x214, 0x46c)  /* GPIO1_1 is ALT0 */
#define PAD_GPIO1_2        IOMUX_PAD(0x218, 0x470)  /* GPIO1_2 is ALT1 */
#define PAD_GPIO1_3        IOMUX_PAD(0x21c, 0x474)  /* GPIO1_3 is ALT0 */
#define PAD_GPIO1_4        IOMUX_PAD(0x220, 0x478)  /* GPIO1_4 is ALT0 */
#define PAD_GPIO1_5        IOMUX_PAD(0x224, 0x47c)  /* GPIO1_5 is ALT0 */
#define PAD_GPIO1_6        IOMUX_PAD(0x228, 0x480)  /* GPIO1_6 is ALT0 */
#define PAD_GPIO1_7        IOMUX_PAD(0x22c, 0x484)  /* GPIO1_7 is ALT0 */

#endif /* IMX37_H */
