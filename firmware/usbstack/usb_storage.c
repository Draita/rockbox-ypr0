/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2007 by Björn Stenberg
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
#include "string.h"
#include "system.h"
#include "usb_core.h"
#include "usb_drv.h"
#include "usb_class_driver.h"
/*#define LOGF_ENABLE*/
#include "logf.h"
#include "storage.h"
#if defined(YPR0N_USB) && !defined(BOOTLOADER)
#include "sdmmc_host.h"
#include "ramlog.h"
#include <stdio.h>
#endif
#include "disk.h"
#include "fs_defines.h"
/* Needed to get at the audio buffer */
#include "audio.h"
#include "usb_storage.h"
/* iTunes and libgpod set the clock with a SCSI command. Not where only storage
 * is wanted. */
#if CONFIG_RTC && !defined(USB_STORAGE_ONLY)
#define USB_STORAGE_SETS_CLOCK
#endif
#ifdef USB_STORAGE_SETS_CLOCK
#include "timefuncs.h"
#endif
#include "core_alloc.h"
#include "panic.h"

#ifdef USB_USE_RAMDISK
#define RAMDISK_SIZE 2048
#endif

/* These defaults allow the operation */
#ifndef USBSTOR_READ_SECTORS_FILTER
#define USBSTOR_READ_SECTORS_FILTER() ({ 0; })
#endif

#ifndef USBSTOR_WRITE_SECTORS_FILTER
#define USBSTOR_WRITE_SECTORS_FILTER() ({ 0; })
#endif

/* the ARC driver currently supports up to 64k USB transfers. This is
 * enough for efficient mass storage support, as commonly host OSes
 * don't do larger SCSI transfers anyway, so larger USB transfers
 * wouldn't buy us anything.
 * Due to being the double-buffering system used, using a smaller write buffer
 * ends up being more efficient. Measurements have shown that 24k to 28k is
 * optimal, except for sd devices that apparently don't gain anything from
 * double-buffering
 */
#ifdef USB_READ_BUFFER_SIZE
#define READ_BUFFER_SIZE USB_READ_BUFFER_SIZE
#else
#if CONFIG_USBOTG == USBOTG_AS3525
/* We'd need to implement multidescriptor dma for sizes >65535 */
#define READ_BUFFER_SIZE (1024*63)
#else
#define READ_BUFFER_SIZE (1024*64)
#endif /* CONFIG_CPU == AS3525 */
#endif /* USB_READ_BUFFER_SIZE */

/* We don't use sizeof() here, because we *need* a multiple of 32 */
#define MAX_CBW_SIZE 512

#ifdef USB_WRITE_BUFFER_SIZE
#define WRITE_BUFFER_SIZE USB_WRITE_BUFFER_SIZE
#else
#if CONFIG_STORAGE_HAS(SD)
#if CONFIG_USBOTG == USBOTG_AS3525
/* We'd need to implement multidescriptor dma for sizes >65535 */
#define WRITE_BUFFER_SIZE (1024*63)
#else
#define WRITE_BUFFER_SIZE (1024*64)
#endif /* CONFIG_CPU == AS3525 */
#else
#define WRITE_BUFFER_SIZE (1024*24)
#endif /* CONFIG_STORAGE_HAS(SD) */
#endif /* USB_WRITE_BUFFER_SIZE */

#define ALLOCATE_BUFFER_SIZE (2*MAX(READ_BUFFER_SIZE,WRITE_BUFFER_SIZE))

/* Written data can sit in RAM after GOOD status (a storage driver that
 * needs storage_flush()): MODE SENSE reports a write cache (caching page,
 * WCE) so the host sends SYNCHRONIZE CACHE before it considers the data
 * safe, which flushes it. */
#ifdef HAVE_STORAGE_FLUSH
#define USB_STORAGE_WRITE_CACHE
#endif

/* bulk-only class specific requests */
#define USB_BULK_RESET_REQUEST   0xff
#define USB_BULK_GET_MAX_LUN     0xfe

#define DIRECT_ACCESS_DEVICE     0x00    /* disks */
#define DEVICE_REMOVABLE         0x80

#define CBW_SIGNATURE            0x43425355
#define CSW_SIGNATURE            0x53425355

#define SCSI_TEST_UNIT_READY      0x00
#define SCSI_INQUIRY              0x12
#define SCSI_MODE_SENSE_6         0x1a
#define SCSI_MODE_SENSE_10        0x5a
#define SCSI_REQUEST_SENSE        0x03
#define SCSI_ALLOW_MEDIUM_REMOVAL 0x1e
#define SCSI_READ_CAPACITY_10     0x25
#define SCSI_READ_CAPACITY_16     0x9e
#define USB_UFI_READ_FORMAT_CAPACITY 0x23
#define SCSI_READ_10              0x28
#define SCSI_WRITE_10             0x2a
#define SCSI_START_STOP_UNIT      0x1b
#define SCSI_REPORT_LUNS          0xa0
#define SCSI_WRITE_BUFFER         0x3b

#define SAT_ATA_PASSTHROUGH_12    0xa1
#define SAT_ATA_PASSTHROUGH_16    0x85

#define SCSI_READ_16              0x88
#define SCSI_WRITE_16             0x8a
#define SCSI_SYNCHRONIZE_CACHE_10 0x35
#define SCSI_SYNCHRONIZE_CACHE_16 0x91

#define UMS_STATUS_GOOD            0x00
#define UMS_STATUS_FAIL            0x01
#define UMS_STATUS_PHASE_ERROR     0x02

#define SENSE_NOT_READY             0x02
#define SENSE_MEDIUM_ERROR          0x03
#define SENSE_ILLEGAL_REQUEST       0x05
#define SENSE_UNIT_ATTENTION        0x06
#define SENSE_DATA_PROTECT          0x07

#define ASC_MEDIUM_NOT_PRESENT      0x3a
#define ASC_INVALID_FIELD_IN_CBD    0x24
#define ASC_LBA_OUT_OF_RANGE        0x21
#define ASC_WRITE_ERROR             0x0C
#define ASC_READ_ERROR              0x11
#define ASC_NOT_READY               0x04
#define ASC_INVALID_COMMAND         0x20
#define ASC_LOGICAL_UNIT_NOT_SUPPORTED 0x25
#define ASC_WRITE_PROTECTED         0x27
#define ASC_MEDIUM_CHANGED          0x28

/* A drive whose driver can only read it is reported write protected */
#ifdef HAVE_STORAGE_READONLY
#define LUN_READONLY(lun)   storage_readonly(lun)
#else
#define LUN_READONLY(lun)   false
#endif

#ifdef USB_STORAGE_FLASH_LUN
/* One more drive, that only the host sees and can only be read. It comes after
 * the others, and isn't there if it could not be opened. */
#include "flash-ypr0n.h"
#define NUM_LUNS            (NUM_DRIVES + 1)
#define FLASH_LUN           NUM_DRIVES
#define lun_count()         (NUM_DRIVES + (flash_ypr0n_sectors() != 0))
#undef  LUN_READONLY
#define LUN_READONLY(lun)   ((lun) == FLASH_LUN || storage_readonly(lun))
#define lun_removable(lun)  ((lun) == FLASH_LUN || storage_removable(lun))
#define lun_in_slot(lun)    ((lun) == FLASH_LUN || storage_present(lun))
#define lun_disk_present(lun) \
    ((lun) == FLASH_LUN || check_disk_present(IF_MD(lun)))
#define lun_get_info(lun, info) \
    ((lun) == FLASH_LUN ? flash_ypr0n_get_info(info) \
                        : storage_get_info(lun, info))
#define lun_read_sectors(lun, start, count, buf) \
    ((lun) == FLASH_LUN ? flash_ypr0n_read(start, count, buf) \
                        : storage_read_sectors(IF_MD(lun,) start, count, buf))
#define lun_write_sectors(lun, start, count, buf) \
    ((lun) == FLASH_LUN ? flash_ypr0n_write(start, count, buf) \
                        : storage_write_sectors(IF_MD(lun,) start, count, buf))
#else
#define NUM_LUNS            NUM_DRIVES
#ifdef HAVE_NAND_PRESENT
#define lun_count()         1       /* the PC only gets the card */
#else
#define lun_count()         storage_num_drives()
#endif
#define lun_removable(lun)  storage_removable(lun)
#define lun_in_slot(lun)    storage_present(lun)
#define lun_disk_present(lun) check_disk_present(IF_MD(lun))
#define lun_get_info(lun, info) storage_get_info(lun, info)
#define lun_read_sectors(lun, start, count, buf) \
    storage_read_sectors(IF_MD(lun,) start, count, buf)
#define lun_write_sectors(lun, start, count, buf) \
    storage_write_sectors(IF_MD(lun,) start, count, buf)
#endif

#if defined(YPR0N_USB) && !defined(BOOTLOADER)
#define USB_STATS
/* What a USB session did, in one line at its end (ramlog_printf(); it reaches
 * last-log.txt the way the rest of the log does, nothing is written to the
 * card for it). Only counters, in the USB thread: the time of every call to
 * the card, and the time between two calls of this driver, which is the
 * time the PC takes. The time of a session is the sum of the parts. */
struct usb_acc { uint32_t ms, us; };

static struct usb_stats
{
    bool started;
    unsigned long t_start, t_exit;
    int exit_kind;                  /* what was asked at the last exit */
    struct usb_acc handler;         /* inside usb_storage_transfer_complete */
    struct usb_acc wait_wdata;      /* nothing to do, a write waits for data */
    struct usb_acc wait_rdata;      /* a read waits for the PC to take it */
    struct usb_acc wait_other;      /* between commands, and the rest */
    struct usb_acc wr_call, rd_call;/* inside the calls to the card */
    uint32_t wr_n, wr_kb, wr_unal, wr_small;
    uint32_t rd_n, rd_kb, rd_unal, rd_small;
} us_stat;

static void us_add(struct usb_acc *a, unsigned long us)
{
    a->us += us;
    a->ms += a->us / 1000;
    a->us %= 1000;
}

/* Count the sectors of one call to the card: kB, not on a 64 kB, under 16 kB */
static void us_count(uint32_t *n, uint32_t *kb, uint32_t *unal,
                     uint32_t *small, sector_t start, int count)
{
    (*n)++;
    *kb += (unsigned int)count / 2;
    if (start % 128)
        (*unal)++;
    if (count < 32)
        (*small)++;
}

static int us_read(int lun, sector_t start, int count, void *buf)
{
    unsigned long t = usec_timer();
    int rc;

    (void)lun;
    rc = lun_read_sectors(lun, start, count, buf);

    us_add(&us_stat.rd_call, usec_timer() - t);
    us_count(&us_stat.rd_n, &us_stat.rd_kb, &us_stat.rd_unal,
             &us_stat.rd_small, start, count);
    return rc;
}

static int us_write(int lun, sector_t start, int count, const void *buf)
{
    unsigned long t = usec_timer();
    int rc;

    (void)lun;
    rc = lun_write_sectors(lun, start, count, buf);

    us_add(&us_stat.wr_call, usec_timer() - t);
    us_count(&us_stat.wr_n, &us_stat.wr_kb, &us_stat.wr_unal,
             &us_stat.wr_small, start, count);
    return rc;
}

#undef lun_read_sectors
#undef lun_write_sectors
#define lun_read_sectors(lun, start, count, buf) \
    us_read(lun, start, count, buf)
#define lun_write_sectors(lun, start, count, buf) \
    us_write(lun, start, count, buf)
#endif /* USB_STATS */

#define ASCQ_BECOMING_READY         0x01

#define SCSI_FORMAT_CAPACITY_FORMATTED_MEDIA 0x02000000

/* storage interface */

#define USB_SC_SCSI      0x06            /* Transparent */
#define USB_PROT_BULK    0x50            /* bulk only */

static struct usb_interface_descriptor __attribute__((aligned(2)))
                                       interface_descriptor =
{
    .bLength            = sizeof(struct usb_interface_descriptor),
    .bDescriptorType    = USB_DT_INTERFACE,
    .bInterfaceNumber   = 0,
    .bAlternateSetting  = 0,
    .bNumEndpoints      = 2,
    .bInterfaceClass    = USB_CLASS_MASS_STORAGE,
    .bInterfaceSubClass = USB_SC_SCSI,
    .bInterfaceProtocol = USB_PROT_BULK,
    .iInterface         = 0
};

static struct usb_endpoint_descriptor __attribute__((aligned(2)))
                                      endpoint_descriptor =
{
    .bLength          = sizeof(struct usb_endpoint_descriptor),
    .bDescriptorType  = USB_DT_ENDPOINT,
    .bEndpointAddress = 0,
    .bmAttributes     = USB_ENDPOINT_XFER_BULK,
    .wMaxPacketSize   = 0,
    .bInterval        = 0
};

struct inquiry_data {
    unsigned char DeviceType;
    unsigned char DeviceTypeModifier;
    unsigned char Versions;
    unsigned char Format;
    unsigned char AdditionalLength;
    unsigned char Reserved[2];
    unsigned char Capability;
    unsigned char VendorId[8];
    unsigned char ProductId[16];
    unsigned char ProductRevisionLevel[4];
} __attribute__ ((packed));

struct report_lun_data {
    unsigned int lun_list_length;
    unsigned int reserved1;
    unsigned char luns[NUM_LUNS][8];
} __attribute__ ((packed));

struct sense_data {
    unsigned char ResponseCode;
    unsigned char Obsolete;
    unsigned char fei_sensekey;
    unsigned int Information;
    unsigned char AdditionalSenseLength;
    unsigned int  CommandSpecificInformation;
    unsigned char AdditionalSenseCode;
    unsigned char AdditionalSenseCodeQualifier;
    unsigned char FieldReplaceableUnitCode;
    unsigned char SKSV;
    unsigned short SenseKeySpecific;
} __attribute__ ((packed));

struct mode_sense_bdesc_longlba {
    unsigned char num_blocks[8];
    unsigned char reserved[4];
    unsigned char block_size[4];
} __attribute__ ((packed));

struct mode_sense_bdesc_shortlba {
    unsigned char density_code;
    unsigned char num_blocks[3];
    unsigned char reserved;
    unsigned char block_size[3];
} __attribute__ ((packed));

struct mode_sense_data_10 {
    unsigned short mode_data_length;
    unsigned char medium_type;
    unsigned char device_specific;
    unsigned char longlba;
    unsigned char reserved;
    unsigned short block_descriptor_length;
    struct mode_sense_bdesc_longlba block_descriptor;
} __attribute__ ((packed));

struct mode_sense_data_6 {
    unsigned char mode_data_length;
    unsigned char medium_type;
    unsigned char device_specific;
    unsigned char block_descriptor_length;
    struct mode_sense_bdesc_shortlba block_descriptor;
} __attribute__ ((packed));

struct command_block_wrapper {
    unsigned int signature;
    unsigned int tag;
    unsigned int data_transfer_length;
    unsigned char flags;
    unsigned char lun;
    unsigned char command_length;
    unsigned char command_block[16];
} __attribute__ ((packed));

struct command_status_wrapper {
    unsigned int signature;
    unsigned int tag;
    unsigned int data_residue;
    unsigned char status;
} __attribute__ ((packed));

struct capacity_10 {
    unsigned char block_count[4];
    unsigned char block_size[4];
} __attribute__ ((packed));

struct capacity_16 {
    unsigned char block_count[8];
    unsigned char block_size[4];
    unsigned char flags[2];
    unsigned char lowest_aligned_lba[2];
    unsigned char reserved[16];     /* the host asks for all 32 bytes */
} __attribute__ ((packed));

struct format_capacity {
    unsigned int following_length;
    unsigned int block_count;
    unsigned int block_size;
} __attribute__ ((packed));


static union {
    unsigned char* transfer_buffer;
    struct inquiry_data* inquiry;
    struct capacity_10* capacity_data_10;
    struct capacity_16* capacity_data_16;
    struct format_capacity* format_capacity_data;
    struct sense_data *sense_data;
    struct mode_sense_data_6 *ms_data_6;
    struct mode_sense_data_10 *ms_data_10;
    struct report_lun_data *lun_data;
    struct command_status_wrapper* csw;
    char *max_lun;
} tb;

static char *cbw_buffer;

static struct {
    sector_t sector;
    unsigned int count;
    unsigned int cur_cmd;
    unsigned int block_size;
    unsigned int tag;
    unsigned int lun;
    unsigned char *data[2];
    unsigned char data_select;
    unsigned int last_result;
    unsigned int data_residue;
    unsigned int data_length;       /* dCBWDataTransferLength */
    bool data_in;                   /* the CBW's direction */
} cur_cmd;

static struct {
    unsigned char sense_key;
    unsigned char information;
    unsigned char asc;
    unsigned char ascq;
} cur_sense_data;

static void handle_scsi(struct command_block_wrapper* cbw);
static void send_csw(int status);
static void reject_command(const struct command_block_wrapper *cbw);
static bool data_stage_ok(bool dev_in, uint64_t dev_len);
static void account_data_transfer(int dir, int status, int length);
static void send_command_result(void *data,int size);
static void send_block_data(void *data,int size);
static void receive_block_data(void *data,int size);
#ifdef USB_STORAGE_SETS_CLOCK
static void receive_time(void);
#endif
static void fill_inquiry(int lun);
static void send_and_read_next(void);
static bool ejected[NUM_LUNS];
#ifdef USB_STORAGE_ONLY
/* A card came in: the host has to forget what it knew of the last one */
static bool changed[NUM_LUNS];
#endif
static bool locked[NUM_LUNS];

static bool set_transfer_range(uint64_t usb_lba, uint32_t usb_count,
                               unsigned int multiplier, sector_t hw_sector_cnt)
{
    usb_lba *= multiplier;

    if(usb_lba > hw_sector_cnt)
        return false;

    uint64_t blocks = (uint64_t)usb_count * multiplier;
    if(usb_lba > hw_sector_cnt || blocks > hw_sector_cnt - usb_lba)
        return false;

    cur_cmd.sector = usb_lba;
    cur_cmd.count = blocks;
    return true;
}

static int usb_interface;

static struct usb_class_driver_ep_allocation ep_allocs[2] = {
    {.type = USB_ENDPOINT_XFER_BULK, .dir = DIR_IN, .optional = false, .mps = -1},
    {.type = USB_ENDPOINT_XFER_BULK, .dir = DIR_OUT, .optional = false, .mps = -1},
};

#define EP_IN (ep_allocs[0].ep)
#define EP_OUT (ep_allocs[1].ep)

#if defined(HAVE_MULTIDRIVE)
static bool skip_first = 0;
#endif

#ifdef USB_USE_RAMDISK
static unsigned char* ramdisk_buffer;
#endif

static enum {
    WAITING_FOR_COMMAND,
    WAITING_FOR_STORAGE,
    SENDING_BLOCKS,
    SENDING_RESULT,
    RECEIVING_BLOCKS,
#ifdef USB_STORAGE_SETS_CLOCK
    RECEIVING_TIME,
#endif
    WAITING_FOR_CSW_COMPLETION_OR_COMMAND,
    WAITING_FOR_CSW_COMPLETION
} state = WAITING_FOR_COMMAND;

/* EP_OUT is armed for the data of a WRITE (or the clock). A command that
 * fails part way leaves it armed, and the CBW receive that follows the CSW
 * must not be set up on top of it. */
static bool out_data = false;

#ifdef USB_STORAGE_SETS_CLOCK
static void yearday_to_daymonth(int yd, int y, int *d, int *m)
{
    static char t[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

    bool leap = (y%4 == 0 && y%100 != 0) || y%400 == 0;
    t[1] = leap ? 29 : 28;

    int i;
    for (i = 0; i < 12 && yd >= t[i]; i++)
        yd -= t[i];

    *d = yd+1;
    *m = i;
}
#endif /* USB_STORAGE_SETS_CLOCK */

static bool check_disk_present(IF_MD_NONVOID(int volume))
{
#ifdef USB_USE_RAMDISK
    return true;
#else
    return disk_present(IF_MD(volume));
#endif
}

#ifdef HAVE_HOTSWAP
static void usb_storage_notify_hotswap(int volume,bool inserted)
{
    logf("notify %d",inserted);
    bool present = inserted && check_disk_present(IF_MD(volume));
    /* nobody tells again that it is there */
    for(int i = 0; inserted && !present && i < 3; i++) {
        sleep(HZ/10);
        present = check_disk_present(IF_MD(volume));
    }
    if(present) {
        ejected[volume] = false;
#ifdef USB_STORAGE_ONLY
        changed[volume] = true;
#endif
    }
    else {
        ejected[volume] = true;
        /* If this happens while the device is locked, weird things may happen.
           At least try to keep our state consistent */
        locked[volume]=false;
    }
}
#endif

#ifdef HAVE_MULTIDRIVE
void usb_set_skip_first_drive(bool skip)
{
#ifdef HAVE_NAND_PRESENT
    skip = false;       /* there is no other */
#endif
    skip_first = skip;
}
#endif

/* called by usb_core_init() */
static void usb_storage_init(void)
{
    logf("usb_storage_init done");
}

static int usb_storage_set_first_interface(int interface)
{
    usb_interface = interface;
    return interface + 1;
}

static int usb_storage_get_config_descriptor(unsigned char *dest,int max_packet_size)
{
    unsigned char *orig_dest = dest;

    interface_descriptor.bInterfaceNumber = usb_interface;
    PACK_DATA(&dest, interface_descriptor);

    endpoint_descriptor.wMaxPacketSize = max_packet_size;

    endpoint_descriptor.bEndpointAddress = EP_IN;
    PACK_DATA(&dest, endpoint_descriptor);

    endpoint_descriptor.bEndpointAddress = EP_OUT;
    PACK_DATA(&dest, endpoint_descriptor);

    return (dest - orig_dest);
}
#if (CONFIG_CPU == IMX31L || defined(CPU_TCC780X) || \
     CONFIG_CPU == S5L8702 || CONFIG_CPU == S5L8701 || CONFIG_CPU == AS3525v2 || \
     defined(BOOTLOADER) || CONFIG_CPU == DM320) && !defined(CPU_PP502x)
#define USB_STATIC_ALLOC
#else
static int usb_handle = 0;
#endif

/* Sets up the buffers and primes the rx endpoint for the first command.
 * The buffers are allocated only once Rockbox has handed the storage over:
 * the host configures the device before every thread has acknowledged the
 * connect, while for example the recording buffer still holds all free
 * memory. Until then the host's first command waits at the endpoint. */
static void start_receiving_commands(void)
{
    /* prime rx endpoint. We only need room for commands */
    state = WAITING_FOR_COMMAND;
#ifdef USB_STATS
    memset(&us_stat, 0, sizeof(us_stat));
    memset(&sdmmc_busy_stat, 0, sizeof(sdmmc_busy_stat));
    us_stat.t_start = us_stat.t_exit = usec_timer();
    us_stat.exit_kind = 2;
    us_stat.started = true;
#endif

#ifdef USB_STATIC_ALLOC
    static unsigned char _cbw_buffer[MAX_CBW_SIZE]
        USB_DEVBSS_ATTR __attribute__((aligned(32)));
    cbw_buffer = (void *)_cbw_buffer;

    static unsigned char _transfer_buffer[ALLOCATE_BUFFER_SIZE]
        USB_DEVBSS_ATTR __attribute__((aligned(32)));
    tb.transfer_buffer = (void *)_transfer_buffer;
#ifdef USB_USE_RAMDISK
    static unsigned char _ramdisk_buffer[RAMDISK_SIZE*SECTOR_SIZE];
    ramdisk_buffer = _ramdisk_buffer;
#endif
#else
    unsigned char * buffer;

    if (usb_handle > 0)
        return; /* already receiving */

#ifdef USB_STORAGE_OWN_BUFFER
    /* Not from buflib: the USB screen also runs from inside a plugin, which
     * may hold all of that until it ends */
    static unsigned char own_buffer[ALLOCATE_BUFFER_SIZE + MAX_CBW_SIZE + 31];
    usb_handle = 1;
    buffer = own_buffer;
#else
    // Add 31 to handle worst-case misalignment
    usb_handle = core_alloc_ex(ALLOCATE_BUFFER_SIZE + MAX_CBW_SIZE + 31,
                               &buflib_ops_locked);
    if (usb_handle < 0) {
        usb_panicf("%s(): OOM", __func__);
        return;
    }

    buffer = core_get_data(usb_handle);
#endif
#if defined(UNCACHED_ADDR) && CONFIG_CPU != AS3525
    cbw_buffer = (void *)UNCACHED_ADDR((unsigned int)(buffer+31) & 0xffffffe0);
#else
    cbw_buffer = (void *)((unsigned int)(buffer+31) & 0xffffffe0);
#endif
    tb.transfer_buffer = cbw_buffer + MAX_CBW_SIZE;
    commit_discard_dcache();
#ifdef USB_USE_RAMDISK
    ramdisk_buffer = tb.transfer_buffer + ALLOCATE_BUFFER_SIZE;
#endif
#endif
    usb_drv_recv_nonblocking(EP_OUT, cbw_buffer, MAX_CBW_SIZE);
}

static bool receiving_commands(void)
{
#ifdef USB_STATIC_ALLOC
    return true;
#else
    return usb_handle > 0;
#endif
}

static int usb_storage_init_connection(void)
{
    logf("ums: set config");
    state = WAITING_FOR_COMMAND;
#ifndef USB_STATIC_ALLOC
    if(usb_exclusive_storage())
#endif
        start_receiving_commands();

    int i;
    for(i=0;i<lun_count();i++) {
        locked[i] = false;
        ejected[i] = !lun_disk_present(i);
#ifdef USB_STORAGE_ONLY
        changed[i] = false;
#endif
        queue_broadcast(SYS_USB_LUN_LOCKED, (i<<16)+0);
    }
    return 0;
}

#ifdef USB_STATS
/* One call of the driver is over, or the session is: what was waited for */
static void us_wait(unsigned long t)
{
    struct usb_acc *w = us_stat.exit_kind == 0 ? &us_stat.wait_wdata :
                        us_stat.exit_kind == 1 ? &us_stat.wait_rdata :
                                                 &us_stat.wait_other;
    us_add(w, t - us_stat.t_exit);
}

static char speed_text[430];

/* What usb_ypr0n_save_speed() writes: the lines of the last session that
 * moved 1 MB or more, once; 0 if there are none. */
int usb_storage_speed_take(char *buf, int size)
{
    int len = strlen(speed_text);

    if (len == 0 || len >= size)
        return 0;
    memcpy(buf, speed_text, len + 1);
    speed_text[0] = 0;
    return len;
}

static void us_report(void)
{
    const struct usb_stats *u = &us_stat;
    const struct sdmmc_busy_stat *b = &sdmmc_busy_stat;
    unsigned long now = usec_timer();
    uint32_t ms, call_us, data_us;
    char l1[220], l2[200];

    if (!u->started)
        return;
    us_wait(now);
    call_us = u->wr_call.ms * 1000 + u->wr_call.us;
    data_us = call_us > b->total_us ? call_us - b->total_us : 0;
    ms = (now - u->t_start) / 1000;
    snprintf(l1, sizeof(l1), "usb %lu ms: wr %lu cmds %lu kB, card busy %lu ms max %lu "
                  "(<1 %lu, 1-10 %lu, 10-30 %lu, >30 %lu), card data %lu ms, "
                  "pc data %lu ms, not on 64 kB %lu, under 16 kB %lu",
                  (unsigned long)ms, (unsigned long)u->wr_n,
                  (unsigned long)u->wr_kb,
                  (unsigned long)(b->total_us / 1000),
                  (unsigned long)(b->longest_us / 1000),
                  (unsigned long)b->under_1ms, (unsigned long)b->under_10ms,
                  (unsigned long)b->under_30ms, (unsigned long)b->over_30ms,
                  (unsigned long)(data_us / 1000),
                  (unsigned long)u->wait_wdata.ms,
                  (unsigned long)u->wr_unal, (unsigned long)u->wr_small);
    ramlog_puts(l1);
    snprintf(l2, sizeof(l2), "usb: rd %lu cmds %lu kB, card %lu ms, pc takes %lu ms, "
                  "not on 64 kB %lu, under 16 kB %lu; other waits %lu ms, "
                  "in the driver %lu ms",
                  (unsigned long)u->rd_n, (unsigned long)u->rd_kb,
                  (unsigned long)u->rd_call.ms, (unsigned long)u->wait_rdata.ms,
                  (unsigned long)u->rd_unal, (unsigned long)u->rd_small,
                  (unsigned long)u->wait_other.ms, (unsigned long)u->handler.ms);
    ramlog_puts(l2);
    /* a session that moved something: for usb-speed.txt, once the card is
     * back and good (usb_ypr0n_save_speed()) */
    if (u->wr_kb + u->rd_kb >= 1024)
        snprintf(speed_text, sizeof(speed_text), "%s\n%s\n", l1, l2);
    us_stat.started = false;
}
#endif /* USB_STATS */

void usb_storage_disconnect(void)
{
#ifdef USB_STATS
    us_report();
#endif
    out_data = false;
#ifdef USB_STORAGE_OWN_BUFFER
    usb_handle = 0;
#elif !defined(USB_STATIC_ALLOC)
    usb_handle = core_free(usb_handle);
#endif
}

/* called by usb_core_transfer_complete() */
#ifdef USB_STATS
static void transfer_complete(int ep,int dir,int status,int length)
#else
static void usb_storage_transfer_complete(int ep,int dir,int status,int length)
#endif
{
    (void)ep;
    struct command_block_wrapper* cbw = (void*)cbw_buffer;
#ifdef USB_STORAGE_SETS_CLOCK
    struct tm tm;
#endif


    logf("transfer result for ep %d/%d %X %d", ep,dir,status, length);

    account_data_transfer(dir, status, length);
    if(dir == USB_DIR_OUT)
        out_data = false;
#ifdef USB_STORAGE_ONLY
    /* A CBW has exactly 31 bytes (BOT 6.2.1). handle_scsi_ready() refuses it
     * without the signature. */
    if(dir == USB_DIR_OUT && length != sizeof(struct command_block_wrapper) &&
       (state == WAITING_FOR_COMMAND ||
        state == WAITING_FOR_CSW_COMPLETION_OR_COMMAND))
        cbw->signature = 0;
#endif

    switch(state) {
        case WAITING_FOR_STORAGE:
            /* The CBW is retained until usb_storage_notify_event(). */
            break;
        case RECEIVING_BLOCKS:
            if(dir==USB_DIR_IN) {
                logf("IN received in RECEIVING");
            }
            logf("scsi write %llu %d", cur_cmd.sector, cur_cmd.count);
            if(status==0) {
                unsigned int expected = MIN(WRITE_BUFFER_SIZE,
                                    cur_cmd.block_size * cur_cmd.count);
                if((unsigned int)length != expected) {
                    logf("unexpected length: %d != %u", length, expected);
                    cur_sense_data.sense_key = SENSE_MEDIUM_ERROR;
                    cur_sense_data.asc = ASC_WRITE_ERROR;
                    cur_sense_data.ascq = 0;
                    send_csw(UMS_STATUS_FAIL);
                    break;
                }

                sector_t next_sector = cur_cmd.sector +
                             (WRITE_BUFFER_SIZE/cur_cmd.block_size);
                unsigned int next_count = cur_cmd.count -
                             MIN(cur_cmd.count,WRITE_BUFFER_SIZE/cur_cmd.block_size);
                int next_select = !cur_cmd.data_select;

                if(next_count!=0) {
                    /* Ask the host to send more, to the other buffer */
                    receive_block_data(cur_cmd.data[next_select],
                                       MIN(WRITE_BUFFER_SIZE,next_count*cur_cmd.block_size));
                }

                /* Now write the data that just came in, while the host is
                   sending the next bit */
#ifdef USB_USE_RAMDISK
                memcpy(ramdisk_buffer + cur_cmd.sector*cur_cmd.block_size,
                        cur_cmd.data[cur_cmd.data_select],
                        MIN(WRITE_BUFFER_SIZE/cur_cmd.block_size, cur_cmd.count)*cur_cmd.block_size);
#else
                /* After an error nothing more is written. The rest is still
                 * taken: it can be on its way already, and to end the command
                 * here would leave data where the next CBW is expected. */
                if (cur_cmd.last_result == 0)
                    cur_cmd.last_result = USBSTOR_WRITE_SECTORS_FILTER();

                if (cur_cmd.last_result == 0) {
                    cur_cmd.last_result = lun_write_sectors(cur_cmd.lun,
                        cur_cmd.sector,
                        MIN(WRITE_BUFFER_SIZE/cur_cmd.block_size, cur_cmd.count),
                        cur_cmd.data[cur_cmd.data_select]);
                }

                if(next_count==0 && cur_cmd.last_result != 0) {
                    send_csw(UMS_STATUS_FAIL);
                    cur_sense_data.sense_key=SENSE_MEDIUM_ERROR;
                    cur_sense_data.asc=ASC_WRITE_ERROR;
                    cur_sense_data.ascq=0;
                    break;
                }
#endif
                if(next_count==0) {
                    send_csw(UMS_STATUS_GOOD);
                }

                /* Switch buffers for the next one */
                cur_cmd.data_select=!cur_cmd.data_select;

                cur_cmd.sector = next_sector;
                cur_cmd.count = next_count;
            }
            else {
                logf("Transfer failed %X",status);
                send_csw(UMS_STATUS_FAIL);
                /* TODO fill in cur_sense_data */
                cur_sense_data.sense_key=0;
                cur_sense_data.information=0;
                cur_sense_data.asc=0;
                cur_sense_data.ascq=0;
            }
            break;
        case WAITING_FOR_CSW_COMPLETION_OR_COMMAND:
            if(dir==USB_DIR_IN) {
                /* This was the CSW */
                state = WAITING_FOR_COMMAND;
            }
            else {
                /* This was the command */
                state = WAITING_FOR_CSW_COMPLETION;
                /* We now have the CBW, but we won't execute it yet to avoid
                 * issues with the still-pending CSW */
            }
            break;
        case WAITING_FOR_COMMAND:
            if(dir==USB_DIR_IN) {
                /* A CSW or data transfer that a bulk reset abandoned. The
                 * buffer holds no new command: running it would fail the
                 * signature check and stall both pipes again. */
                logf("IN received in WAITING_FOR_COMMAND");
                break;
            }
            handle_scsi(cbw);
            break;
        case WAITING_FOR_CSW_COMPLETION:
            if(dir==USB_DIR_OUT) {
                logf("OUT received in WAITING_FOR_CSW_COMPLETION");
            }
            handle_scsi(cbw);
            break;
        case SENDING_RESULT:
            if(dir==USB_DIR_OUT) {
                logf("OUT received in SENDING");
            }
            if(status==0) {
                //logf("data sent, now send csw");
                send_csw(UMS_STATUS_GOOD);
            }
            else {
                logf("Transfer failed %X",status);
                send_csw(UMS_STATUS_FAIL);
                /* TODO fill in cur_sense_data */
                cur_sense_data.sense_key=0;
                cur_sense_data.information=0;
                cur_sense_data.asc=0;
                cur_sense_data.ascq=0;
            }
            break;
        case SENDING_BLOCKS:
            if(dir==USB_DIR_OUT) {
                logf("OUT received in SENDING");
            }
            if(status==0) {
                if(cur_cmd.count==0) {
                    //logf("data sent, now send csw");
                    if(cur_cmd.last_result!=0) {
                        /* The last read failed. */
                        send_csw(UMS_STATUS_FAIL);
                        cur_sense_data.sense_key=SENSE_MEDIUM_ERROR;
                        cur_sense_data.asc=ASC_READ_ERROR;
                        cur_sense_data.ascq=0;
                        return;
                    }
                    else
                        send_csw(UMS_STATUS_GOOD);
                }
                else {
                    send_and_read_next();
                }
            }
            else {
                logf("Transfer failed %X",status);
                send_csw(UMS_STATUS_FAIL);
                /* TODO fill in cur_sense_data */
                cur_sense_data.sense_key=0;
                cur_sense_data.information=0;
                cur_sense_data.asc=0;
                cur_sense_data.ascq=0;
            }
            break;
#ifdef USB_STORAGE_SETS_CLOCK
        case RECEIVING_TIME:
            tm.tm_year=(tb.transfer_buffer[0]<<8)+tb.transfer_buffer[1] - 1900;
            tm.tm_yday=(tb.transfer_buffer[2]<<8)+tb.transfer_buffer[3];
            tm.tm_hour=tb.transfer_buffer[5];
            tm.tm_min=tb.transfer_buffer[6];
            tm.tm_sec=tb.transfer_buffer[7];
            yearday_to_daymonth(tm.tm_yday,tm.tm_year + 1900,&tm.tm_mday,&tm.tm_mon);
            set_day_of_week(&tm);
            set_time(&tm);
            send_csw(UMS_STATUS_GOOD);
            break;
#endif /* USB_STORAGE_SETS_CLOCK */
    }
}

#if CONFIG_STORAGE_HAS(ATA)
static void usb_storage_send_ata_identify(void)
{
    unsigned short* identify_info = ata_get_identify();

    for (int i = 0 ; i < ATA_IDENTIFY_WORDS ; i++) {
        tb.transfer_buffer[i*2] = identify_info[i] & 0xff;
        tb.transfer_buffer[i*2+1] = identify_info[i] >> 8;
    }
    cur_cmd.count = 0;
    cur_cmd.last_result = 0;
    /* IDENTIFY can be the first data command after SET_CONFIGURATION.
     * cur_cmd.data[] belongs to previous READ/WRITE commands and may be
     * unset, or refer to a buffer freed by a USB reset. */
    if(data_stage_ok(true, ATA_IDENTIFY_WORDS * 2))
        send_block_data(tb.transfer_buffer, ATA_IDENTIFY_WORDS * 2);
}
#ifdef HAVE_ATA_SMART
static void usb_storage_send_smart(uint8_t cmd)
{
    ata_read_smart((struct ata_smart_values*) tb.transfer_buffer, cmd);
    cur_cmd.count = 0;
    cur_cmd.last_result = 0;
    cur_cmd.data[0] = tb.transfer_buffer;
    if(data_stage_ok(true, 512))
        send_block_data(cur_cmd.data[0], 512);
}
#endif /* HAVE_ATA_SMART */
#endif /* CONFIG_STORAGE_HAS(ATA) */

/* called by usb_core_control_request() */
static bool usb_storage_control_request(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    (void)reqdata_size;

    bool handled = false;

    switch (req->bRequest) {
        case USB_BULK_GET_MAX_LUN: {
            /* comes before the handover, without the transfer buffer */
            reqdata[0] = lun_count() - 1;
#if defined(HAVE_MULTIDRIVE)
            if(skip_first) reqdata[0]--;
#endif
            logf("ums: getmaxlun");
            usb_core_control_response(USB_CONTROL_ACK, reqdata, 1);
            handled = true;
            break;
        }

        case USB_BULK_RESET_REQUEST:
            logf("ums: bulk reset");
            /* BOT 3.1: the reset readies the device for the next CBW, and
             * the device shall preserve its data toggle bits and STALL
             * conditions; the host clears the halts next (BOT 5.3.4). */
#ifdef USB_HAS_RESET_ENDPOINT
            /* Drop whatever transfer the host abandoned: an armed IN would
             * answer the next command with stale data, an armed OUT would
             * take the next CBW as write data, and after an invalid CBW or
             * a cancelled transfer nothing waits for a CBW at all. Then
             * accept a new CBW, discarding any retained one: do not replay
             * a cancelled command. */
            usb_drv_reset_endpoint(EP_IN, true);
            usb_drv_reset_endpoint(EP_OUT, false);
            out_data = false;
            /* Before the handover there is no buffer yet, and
             * start_receiving_commands() does this */
            if(receiving_commands())
                usb_drv_recv_nonblocking(EP_OUT, cbw_buffer, MAX_CBW_SIZE);
#else
            /* Without a way to cancel one endpoint's transfer, a CBW receive
             * can only be armed where none is pending. A driver should
             * implement usb_drv_reset_endpoint() (see usb_drv.h). */
            if(state == WAITING_FOR_STORAGE) {
                /* Discard the retained CBW on host reset and accept a new
                 * one; do not replay the cancelled command when ready. */
                usb_drv_recv_nonblocking(EP_OUT, cbw_buffer, MAX_CBW_SIZE);
            }
#endif
            state = WAITING_FOR_COMMAND;
            usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
            handled = true;
            break;
    }

    return handled;
}

static void send_and_read_next(void)
{
    int result = USBSTOR_READ_SECTORS_FILTER();

    if(result != 0 && cur_cmd.last_result == 0)
        cur_cmd.last_result = result;

    send_block_data(cur_cmd.data[cur_cmd.data_select],
                    MIN(READ_BUFFER_SIZE,cur_cmd.count*cur_cmd.block_size));

    /* Switch buffers for the next one */
    cur_cmd.data_select=!cur_cmd.data_select;

    cur_cmd.sector+=(READ_BUFFER_SIZE/cur_cmd.block_size);
    cur_cmd.count-=MIN(cur_cmd.count,READ_BUFFER_SIZE/cur_cmd.block_size);

    if(cur_cmd.count!=0) {
        /* already read the next bit, so we can send it out immediately when the
         * current transfer completes.  */
#ifdef USB_USE_RAMDISK
        memcpy(cur_cmd.data[cur_cmd.data_select],
                ramdisk_buffer + cur_cmd.sector*cur_cmd.block_size,
                MIN(READ_BUFFER_SIZE/cur_cmd.block_size, cur_cmd.count)*cur_cmd.block_size);
#else
        result = lun_read_sectors(cur_cmd.lun,
                cur_cmd.sector,
                MIN(READ_BUFFER_SIZE/cur_cmd.block_size, cur_cmd.count),
                cur_cmd.data[cur_cmd.data_select]);
        if(cur_cmd.last_result == 0)
            cur_cmd.last_result = result;

#endif
    }
}
/****************************************************************************/

/* caching mode page (SBC), returned with "all pages" and on its own:
 * WCE when written data can wait in RAM for SYNCHRONIZE CACHE */
#define CACHING_PAGE_SIZE 20
static unsigned int put_caching_page(unsigned char *p, unsigned int lun)
{
    (void)lun;  /* LUN_READONLY() may not use it */
    memset(p, 0, CACHING_PAGE_SIZE);
    p[0] = 0x08;                        /* page code */
    p[1] = CACHING_PAGE_SIZE - 2;       /* page length */
#ifdef USB_STORAGE_WRITE_CACHE
    if (!LUN_READONLY(lun))
    {
        p[2] = 0x04;                    /* WCE */
    }
#endif
    return CACHING_PAGE_SIZE;
}

static void handle_scsi_ready(struct command_block_wrapper* cbw)
{
    struct storage_info info;
    /* What the device means to send. The host's dCBWDataTransferLength is
     * checked against it when the data stage starts (data_stage_ok()). */
    unsigned int length = ~0u;
    sector_t hw_sector_count;
    unsigned int hw_sector_size;
    unsigned short lun = cbw->lun;
    bool lun_present=true;

    if(letoh32(cbw->signature) != CBW_SIGNATURE) {
        logf("ums: bad cbw signature (%x)", cbw->signature);
        usb_drv_stall(EP_IN, true,true);
        usb_drv_stall(EP_OUT, true,false);
        return;
    }
    /* Clear the signature to prevent possible bugs elsewhere
     * to trigger a second execution of the same command with
     * bogus data */
    cbw->signature=0;

#if defined(HAVE_MULTIDRIVE)
    if(skip_first) lun++;
#endif

    /* The LUN comes from the host and indexes ejected[] and locked[], so
     * refuse one past the last drive before it is used anywhere. */
    if(lun >= lun_count()) {
        cur_cmd.data_residue = letoh32(cbw->data_transfer_length);
        cur_cmd.data_length = cur_cmd.data_residue;
        cur_cmd.data_in = (cbw->flags & USB_DIR_IN) != 0;
        cur_cmd.tag = cbw->tag;
        reject_command(cbw);
        cur_sense_data.asc = ASC_LOGICAL_UNIT_NOT_SUPPORTED;
        return;
    }

    lun_get_info(lun,&info);
#ifdef USB_USE_RAMDISK
    hw_sector_size = SECTOR_SIZE;
    hw_sector_count = RAMDISK_SIZE;
#else
    hw_sector_size=info.sector_size;
    hw_sector_count=info.num_sectors;
#endif

    if(lun_removable(lun) && !lun_in_slot(lun))
        ejected[lun] = true;

    if(ejected[lun])
        lun_present = false;
#ifdef USB_STORAGE_ONLY
    else if(hw_sector_count == 0) {
        /* The driver lost the card, by an error or because it is being pulled:
         * only the next access starts it again */
        if(lun_disk_present(lun)) {
            lun_get_info(lun,&info);
            hw_sector_count = info.num_sectors;
        }
        lun_present = hw_sector_count != 0;
    }
#endif

    unsigned int block_size_mult = 1; /* Number of LOGICAL storage device blocks in each USB block */
#ifdef MAX_VIRT_SECTOR_SIZE
    block_size_mult = disk_get_sector_multiplier(IF_MD(lun));
#endif

    uint32_t bsize = hw_sector_size*block_size_mult;
    sector_t bcount = hw_sector_count/block_size_mult;

    cur_cmd.data_residue = letoh32(cbw->data_transfer_length);
    cur_cmd.data_length = cur_cmd.data_residue;
    cur_cmd.data_in = (cbw->flags & USB_DIR_IN) != 0;
    cur_cmd.tag = cbw->tag;
    cur_cmd.lun = lun;
    cur_cmd.cur_cmd = cbw->command_block[0];

#ifdef USB_STORAGE_ONLY
    if(changed[lun] && lun_present &&
       cbw->command_block[0] != SCSI_INQUIRY &&
       cbw->command_block[0] != SCSI_REPORT_LUNS &&
       cbw->command_block[0] != SCSI_REQUEST_SENSE) {
        changed[lun] = false;
        send_csw(UMS_STATUS_FAIL);
        cur_sense_data.sense_key=SENSE_UNIT_ATTENTION;
        cur_sense_data.asc=ASC_MEDIUM_CHANGED;
        cur_sense_data.ascq=0;
        return;
    }
#endif

    switch (cbw->command_block[0]) {
        case SCSI_TEST_UNIT_READY:
            logf("scsi test_unit_ready %d",lun);
            if(lun_present) {
                send_csw(UMS_STATUS_GOOD);
            }
            else {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_NOT_READY;
                cur_sense_data.asc=ASC_MEDIUM_NOT_PRESENT;
                cur_sense_data.ascq=0;
            }
            break;

        case SCSI_REPORT_LUNS: {
            logf("scsi report luns %d",lun);
            unsigned int allocation_length=0;
            int i;
            unsigned int response_length = 8+8*lun_count();
            allocation_length|=(cbw->command_block[6]<<24);
            allocation_length|=(cbw->command_block[7]<<16);
            allocation_length|=(cbw->command_block[8]<<8);
            allocation_length|=(cbw->command_block[9]);
            memset(tb.lun_data,0,sizeof(struct report_lun_data));
            tb.lun_data->lun_list_length=htobe32(8*lun_count());
            for(i=0;i<lun_count();i++)
            {
#ifdef USB_STORAGE_FLASH_LUN
                tb.lun_data->luns[i][1]=i;  /* this byte is the number (SAM) */
#else
                if(lun_removable(i))
                    tb.lun_data->luns[i][1]=1;
                else
                    tb.lun_data->luns[i][1]=0;
#endif
            }
            length = MIN(length, allocation_length);
            send_command_result(tb.lun_data,
                                MIN(response_length, length));
            break;
        }

        case SCSI_INQUIRY:
            logf("scsi inquiry %d",lun);
            fill_inquiry(lun);
            length = MIN(length, cbw->command_block[4]);
            send_command_result(tb.inquiry,
                                MIN(sizeof(struct inquiry_data), length));
            break;

        case SCSI_REQUEST_SENSE: {
            tb.sense_data->ResponseCode=0x70;/*current error*/
            tb.sense_data->Obsolete=0;
            tb.sense_data->fei_sensekey=cur_sense_data.sense_key&0x0f;
            tb.sense_data->Information=cur_sense_data.information;
            tb.sense_data->AdditionalSenseLength=10;
            tb.sense_data->CommandSpecificInformation=0;
            tb.sense_data->AdditionalSenseCode=cur_sense_data.asc;
            tb.sense_data->AdditionalSenseCodeQualifier=cur_sense_data.ascq;
            tb.sense_data->FieldReplaceableUnitCode=0;
            tb.sense_data->SKSV=0;
            tb.sense_data->SenseKeySpecific=0;
            logf("scsi request_sense %d",lun);
            length = MIN(length, cbw->command_block[4]);
            send_command_result(tb.sense_data,
                                MIN(sizeof(struct sense_data), length));
            break;
        }

        case SCSI_MODE_SENSE_10: {
            if(!lun_present) {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_NOT_READY;
                cur_sense_data.asc=ASC_MEDIUM_NOT_PRESENT;
                cur_sense_data.ascq=0;
                break;
            }
            /*unsigned char pc = (cbw->command_block[2] & 0xc0) >>6;*/
            unsigned char page_code = cbw->command_block[2] & 0x3f;
            logf("scsi mode_sense_10 %d %X",lun,page_code);
            switch(page_code) {
                case 0x3f:
                case 0x08: {
                    unsigned int total = sizeof(struct mode_sense_data_10) +
                        put_caching_page((unsigned char *)tb.ms_data_10 +
                                         sizeof(struct mode_sense_data_10), lun);
                    tb.ms_data_10->mode_data_length = htobe16(total-2);
                    tb.ms_data_10->medium_type = 0;
                    tb.ms_data_10->device_specific =
                        LUN_READONLY(lun) ? 0x80 : 0;
                    tb.ms_data_10->reserved = 0;
                    tb.ms_data_10->longlba = 1;
                    tb.ms_data_10->block_descriptor_length =
                        htobe16(sizeof(struct mode_sense_bdesc_longlba));

                    memset(tb.ms_data_10->block_descriptor.reserved,0,4);

#ifdef STORAGE_64BIT_SECTOR
                    tb.ms_data_10->block_descriptor.num_blocks[2] =
                        (bcount & 0xff00000000ULL)>>40;
                    tb.ms_data_10->block_descriptor.num_blocks[3] =
                        (bcount & 0x00ff000000ULL)>>32;
#else
                    tb.ms_data_10->block_descriptor.num_blocks[2] = 0;
                    tb.ms_data_10->block_descriptor.num_blocks[3] = 0;
#endif
                    tb.ms_data_10->block_descriptor.num_blocks[4] =
                        (bcount & 0xff000000)>>24;
                    tb.ms_data_10->block_descriptor.num_blocks[5] =
                        (bcount & 0x00ff0000)>>16;
                    tb.ms_data_10->block_descriptor.num_blocks[6] =
                        (bcount & 0x0000ff00)>>8;
                    tb.ms_data_10->block_descriptor.num_blocks[7] =
                        (bcount & 0x000000ff);

                    tb.ms_data_10->block_descriptor.block_size[0] =
                        (bsize & 0xff000000)>>24;
                    tb.ms_data_10->block_descriptor.block_size[1] =
                        (bsize & 0x00ff0000)>>16;
                    tb.ms_data_10->block_descriptor.block_size[2] =
                        (bsize & 0x0000ff00)>>8;
                    tb.ms_data_10->block_descriptor.block_size[3] =
                        (bsize & 0x000000ff);
                    length = MIN(length, load_be16(&cbw->command_block[7]));
                    send_command_result(tb.ms_data_10, MIN(total, length));
                    break;
                }
                default:
                    send_csw(UMS_STATUS_FAIL);
                    cur_sense_data.sense_key=SENSE_ILLEGAL_REQUEST;
                    cur_sense_data.asc=ASC_INVALID_FIELD_IN_CBD;
                    cur_sense_data.ascq=0;
                    break;
            }
            break;
        }

        case SCSI_MODE_SENSE_6: {
            if(!lun_present) {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_NOT_READY;
                cur_sense_data.asc=ASC_MEDIUM_NOT_PRESENT;
                cur_sense_data.ascq=0;
                break;
            }
            /*unsigned char pc = (cbw->command_block[2] & 0xc0) >>6;*/
            unsigned char page_code = cbw->command_block[2] & 0x3f;
            logf("scsi mode_sense_6 %d %X",lun,page_code);
            switch(page_code) {
                case 0x3f:
                case 0x08: {
                    /* All supported pages: the caching page. */
                    unsigned int total = sizeof(struct mode_sense_data_6) +
                        put_caching_page((unsigned char *)tb.ms_data_6 +
                                         sizeof(struct mode_sense_data_6), lun);
                    tb.ms_data_6->mode_data_length = total-1;
                    tb.ms_data_6->medium_type = 0;
                    tb.ms_data_6->device_specific =
                        LUN_READONLY(lun) ? 0x80 : 0;
                    tb.ms_data_6->block_descriptor_length =
                        sizeof(struct mode_sense_bdesc_shortlba);
                    tb.ms_data_6->block_descriptor.density_code = 0;
                    tb.ms_data_6->block_descriptor.reserved = 0;
                    if(bcount > 0xffffff) {
                        tb.ms_data_6->block_descriptor.num_blocks[0] = 0xff;
                        tb.ms_data_6->block_descriptor.num_blocks[1] = 0xff;
                        tb.ms_data_6->block_descriptor.num_blocks[2] = 0xff;
                    } else {
                        tb.ms_data_6->block_descriptor.num_blocks[0] =
                            (bcount & 0xff0000)>>16;
                        tb.ms_data_6->block_descriptor.num_blocks[1] =
                            (bcount & 0x00ff00)>>8;
                        tb.ms_data_6->block_descriptor.num_blocks[2] =
                            (bcount & 0x0000ff);
                    }
                    tb.ms_data_6->block_descriptor.block_size[0] =
                        (bsize & 0xff0000)>>16;
                    tb.ms_data_6->block_descriptor.block_size[1] =
                        (bsize & 0x00ff00)>>8;
                    tb.ms_data_6->block_descriptor.block_size[2] =
                        (bsize & 0x0000ff);
                    length = MIN(length, cbw->command_block[4]);
                    send_command_result(tb.ms_data_6, MIN(total, length));
                    break;
                }
                default:
                    send_csw(UMS_STATUS_FAIL);
                    cur_sense_data.sense_key=SENSE_ILLEGAL_REQUEST;
                    cur_sense_data.asc=ASC_INVALID_FIELD_IN_CBD;
                    cur_sense_data.ascq=0;
                    break;
            }
            break;
        }

        /* Without a cache there is nothing to do, but Windows asks anyway */
#if defined(USB_STORAGE_WRITE_CACHE) || defined(USB_STORAGE_ONLY)
        case SCSI_SYNCHRONIZE_CACHE_10:
        case SCSI_SYNCHRONIZE_CACHE_16: {
            /* the driver's cache */
            logf("scsi synchronize cache %d",lun);
            int rc = 0;
#ifdef HAVE_STORAGE_FLUSH
            rc = storage_flush();
#endif
            if (rc < 0)
            {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_MEDIUM_ERROR;
                cur_sense_data.asc=ASC_WRITE_ERROR;
                cur_sense_data.ascq=0;
            }
            else
            {
                send_csw(UMS_STATUS_GOOD);
            }
            break;
        }
#endif

        case SCSI_START_STOP_UNIT:
            logf("scsi start_stop unit %d",lun);
            if((cbw->command_block[4] & 0xf0) == 0) /*load/eject bit is valid*/
            { /* Process start and eject bits */
                logf("scsi load/eject");
                if((cbw->command_block[4] & 0x01) == 0) /* Don't start */
                {
#ifdef HAVE_STORAGE_FLUSH
                    /* The host stops or ejects the unit when it is done with
                     * it - "safely remove" - and may cut power next. Commit
                     * what the storage driver still holds in RAM, such as a
                     * flash translation layer's part-written pages. */
                    storage_flush();
#endif
                    if((cbw->command_block[4] & 0x02) != 0) /* eject */
                    {
                        logf("scsi eject");
                        ejected[lun]=true;
#ifdef USB_FAIL_SOFT
                        if(lun < NUM_DRIVES) /* the others may stay */
                            usb_ejected_by_host();
#endif
                    }
                }
            }
            send_csw(UMS_STATUS_GOOD);
            break;

        case SCSI_ALLOW_MEDIUM_REMOVAL:
            logf("scsi allow_medium_removal %d",lun);
            if((cbw->command_block[4] & 0x03) == 0) {
                locked[lun]=false;
                queue_broadcast(SYS_USB_LUN_LOCKED, (lun<<16)+0);
            }
            else {
                locked[lun]=true;
                queue_broadcast(SYS_USB_LUN_LOCKED, (lun<<16)+1);
            }
            send_csw(UMS_STATUS_GOOD);
            break;

        case USB_UFI_READ_FORMAT_CAPACITY: {
            logf("usb ufi read_format_capacity %d",lun);
            if(lun_present) {
                tb.format_capacity_data->following_length=htobe32(8);
                /* "block count" actually means "number of last block" */
                if (bcount > 0xffffffff)
                    tb.format_capacity_data->block_count = 0xffffffff;
                else
                    tb.format_capacity_data->block_count = htobe32(bcount - 1);
                tb.format_capacity_data->block_size = htobe32(bsize);
                tb.format_capacity_data->block_size |=
                    htobe32(SCSI_FORMAT_CAPACITY_FORMATTED_MEDIA);

                length = MIN(length, load_be16(&cbw->command_block[7]));
                send_command_result(tb.format_capacity_data,
                    MIN(sizeof(struct format_capacity), length));
           }
           else {
               send_csw(UMS_STATUS_FAIL);
               cur_sense_data.sense_key=SENSE_NOT_READY;
               cur_sense_data.asc=ASC_MEDIUM_NOT_PRESENT;
               cur_sense_data.ascq=0;
           }
           break;
        }

        case SCSI_READ_CAPACITY_10: {
            logf("scsi read_capacity10 %d",lun);

            if(lun_present) {
                /* "block count" actually means "number of last block" */
                if (bcount >= 0xffffffff) {
                    tb.capacity_data_10->block_count[0] = 0xff;
                    tb.capacity_data_10->block_count[1] = 0xff;
                    tb.capacity_data_10->block_count[2] = 0xff;
                    tb.capacity_data_10->block_count[3] = 0xff;
                } else {
                    tb.capacity_data_10->block_count[0] = ((bcount-1) & 0xff000000)>>24;
                    tb.capacity_data_10->block_count[1] = ((bcount-1) & 0x00ff0000)>>16;
                    tb.capacity_data_10->block_count[2] = ((bcount-1) & 0x0000ff00)>>8;
                    tb.capacity_data_10->block_count[3] = ((bcount-1) & 0x000000ff);
                }
                tb.capacity_data_10->block_size[0] = (bsize & 0xff000000)>>24;
                tb.capacity_data_10->block_size[1] = (bsize & 0x00ff0000)>>16;
                tb.capacity_data_10->block_size[2] = (bsize & 0x0000ff00)>>8;
                tb.capacity_data_10->block_size[3] = (bsize & 0x000000ff);

                send_command_result(tb.capacity_data_10,
                    MIN(sizeof(struct capacity_10), length));
            } else {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_NOT_READY;
                cur_sense_data.asc=ASC_MEDIUM_NOT_PRESENT;
                cur_sense_data.ascq=0;
            }
            break;
        }
        case SCSI_READ_CAPACITY_16: {
            logf("scsi read_capacity16 %d",lun);

            if(lun_present) {
                memset(tb.capacity_data_16, 0, sizeof(struct capacity_16));
                /* "block count" actually means "number of last block" */
#ifdef STORAGE_64BIT_SECTOR
                    tb.capacity_data_16->block_count[2] =
                        ((bcount-1) & 0xff00000000ULL)>>40;
                    tb.capacity_data_16->block_count[3] =
                        ((bcount-1) & 0x00ff000000ULL)>>32;
#else
                    tb.capacity_data_16->block_count[2] = 0;
                    tb.capacity_data_16->block_count[3] = 0;
#endif
                    tb.capacity_data_16->block_count[4] =
                        ((bcount-1) & 0xff000000)>>24;
                    tb.capacity_data_16->block_count[5] =
                        ((bcount-1) & 0x00ff0000)>>16;
                    tb.capacity_data_16->block_count[6] =
                        ((bcount-1) & 0x0000ff00)>>8;
                    tb.capacity_data_16->block_count[7] =
                        ((bcount-1) & 0x000000ff);

                tb.capacity_data_16->block_size[0] = (bsize & 0xff000000)>>24;
                tb.capacity_data_16->block_size[1] = (bsize & 0x00ff0000)>>16;
                tb.capacity_data_16->block_size[2] = (bsize & 0x0000ff00)>>8;
                tb.capacity_data_16->block_size[3] = (bsize & 0x000000ff);

                uint16_t flags = htobe16((1<<12) | find_first_set_bit(block_size_mult));
                memcpy(tb.capacity_data_16->flags, &flags, sizeof(flags));

                tb.capacity_data_16->lowest_aligned_lba[0] = 0;
                tb.capacity_data_16->lowest_aligned_lba[1] = 1;

                send_command_result(tb.capacity_data_16,
                    MIN(sizeof(struct capacity_16),
                        MIN(length, load_be32(&cbw->command_block[10]))));
            } else {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_NOT_READY;
                cur_sense_data.asc=ASC_MEDIUM_NOT_PRESENT;
                cur_sense_data.ascq=0;
            }
            break;
        }
        case SCSI_READ_10:
            logf("scsi read10 %d",lun);
            if(!lun_present) {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_NOT_READY;
                cur_sense_data.asc=ASC_MEDIUM_NOT_PRESENT;
                cur_sense_data.ascq=0;
                break;
            }
            cur_cmd.data[0] = tb.transfer_buffer;
            cur_cmd.data[1] = &tb.transfer_buffer[READ_BUFFER_SIZE];
            cur_cmd.data_select=0;
            cur_cmd.block_size = hw_sector_size;

            if(!set_transfer_range(load_be32(&cbw->command_block[2]),
                                   load_be16(&cbw->command_block[7]),
                                   block_size_mult, hw_sector_count)) {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_ILLEGAL_REQUEST;
                cur_sense_data.asc=ASC_LBA_OUT_OF_RANGE;
                cur_sense_data.ascq=0;
            }
            else if(!data_stage_ok(true,
                        (uint64_t)cur_cmd.count * cur_cmd.block_size)) {
                /* phase error sent */
            }
            else if(cur_cmd.count == 0) {
                /* a transfer length of 0 moves no data (SBC) */
                send_csw(UMS_STATUS_GOOD);
            }
            else {
                logf("scsi read %llu %d", cur_cmd.sector, cur_cmd.count);
#ifdef USB_USE_RAMDISK
                memcpy(cur_cmd.data[cur_cmd.data_select],
                        ramdisk_buffer + cur_cmd.sector*cur_cmd.block_size,
                        MIN(READ_BUFFER_SIZE/cur_cmd.block_size,cur_cmd.count)*cur_cmd.block_size);
#else
                cur_cmd.last_result = lun_read_sectors(cur_cmd.lun,
                        cur_cmd.sector,
                        MIN(READ_BUFFER_SIZE/cur_cmd.block_size, cur_cmd.count),
                        cur_cmd.data[cur_cmd.data_select]);
#endif
                send_and_read_next();
            }
            break;
#ifdef STORAGE_64BIT_SECTOR
        case SCSI_READ_16:
            logf("scsi read16 %d",lun);
            if(!lun_present) {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_NOT_READY;
                cur_sense_data.asc=ASC_MEDIUM_NOT_PRESENT;
                cur_sense_data.ascq=0;
                break;
            }
            cur_cmd.data[0] = tb.transfer_buffer;
            cur_cmd.data[1] = &tb.transfer_buffer[READ_BUFFER_SIZE];
            cur_cmd.data_select=0;
            cur_cmd.block_size = hw_sector_size;

            if(!set_transfer_range(load_be64(&cbw->command_block[2]),
                                   load_be32(&cbw->command_block[10]),
                                   block_size_mult, hw_sector_count)) {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_ILLEGAL_REQUEST;
                cur_sense_data.asc=ASC_LBA_OUT_OF_RANGE;
                cur_sense_data.ascq=0;
            }
            else if(!data_stage_ok(true,
                        (uint64_t)cur_cmd.count * cur_cmd.block_size)) {
                /* phase error sent */
            }
            else if(cur_cmd.count == 0) {
                /* a transfer length of 0 moves no data (SBC) */
                send_csw(UMS_STATUS_GOOD);
            }
            else {
                logf("scsi read %llu %d", cur_cmd.sector, cur_cmd.count);
#ifdef USB_USE_RAMDISK
                memcpy(cur_cmd.data[cur_cmd.data_select],
                        ramdisk_buffer + cur_cmd.sector*cur_cmd.block_size,
                        MIN(READ_BUFFER_SIZE/cur_cmd.block_size,cur_cmd.count)*cur_cmd.block_size);
#else
                cur_cmd.last_result = lun_read_sectors(cur_cmd.lun,
                        cur_cmd.sector,
                        MIN(READ_BUFFER_SIZE/cur_cmd.block_size, cur_cmd.count),
                        cur_cmd.data[cur_cmd.data_select]);
#endif
                send_and_read_next();
            }
            break;
#endif
        case SCSI_WRITE_10:
            logf("scsi write10 %d",lun);
            if(!lun_present) {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_NOT_READY;
                cur_sense_data.asc=ASC_MEDIUM_NOT_PRESENT;
                cur_sense_data.ascq=0;
                break;
            }
            if(LUN_READONLY(lun)) {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_DATA_PROTECT;
                cur_sense_data.asc=ASC_WRITE_PROTECTED;
                cur_sense_data.ascq=0;
                break;
            }
            cur_cmd.data[0] = tb.transfer_buffer;
            cur_cmd.data[1] = &tb.transfer_buffer[WRITE_BUFFER_SIZE];
            cur_cmd.data_select=0;
            cur_cmd.last_result = 0;
            cur_cmd.block_size = hw_sector_size;

            /* expect data */
            if(!set_transfer_range(load_be32(&cbw->command_block[2]),
                                   load_be16(&cbw->command_block[7]),
                                   block_size_mult, hw_sector_count)) {
                /* the host is about to send the data: stall it */
                reject_command(cbw);
                cur_sense_data.asc=ASC_LBA_OUT_OF_RANGE;
            }
            else if(!data_stage_ok(false,
                        (uint64_t)cur_cmd.count * cur_cmd.block_size)) {
                /* phase error sent */
            }
            else if(cur_cmd.count == 0) {
                /* a transfer length of 0 moves no data (SBC) */
                send_csw(UMS_STATUS_GOOD);
            }
            else {
                receive_block_data(cur_cmd.data[0],
                        MIN(WRITE_BUFFER_SIZE, cur_cmd.count*cur_cmd.block_size));
            }
            break;
#ifdef STORAGE_64BIT_SECTOR
        case SCSI_WRITE_16:
            logf("scsi write16 %d",lun);
            if(!lun_present) {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_NOT_READY;
                cur_sense_data.asc=ASC_MEDIUM_NOT_PRESENT;
                cur_sense_data.ascq=0;
                break;
            }
            if(LUN_READONLY(lun)) {
                send_csw(UMS_STATUS_FAIL);
                cur_sense_data.sense_key=SENSE_DATA_PROTECT;
                cur_sense_data.asc=ASC_WRITE_PROTECTED;
                cur_sense_data.ascq=0;
                break;
            }
            cur_cmd.data[0] = tb.transfer_buffer;
            cur_cmd.data[1] = &tb.transfer_buffer[WRITE_BUFFER_SIZE];
            cur_cmd.data_select=0;
            cur_cmd.last_result = 0;
            cur_cmd.block_size = hw_sector_size;

            /* expect data */
            if(!set_transfer_range(load_be64(&cbw->command_block[2]),
                                   load_be32(&cbw->command_block[10]),
                                   block_size_mult, hw_sector_count)) {
                /* the host is about to send the data: stall it */
                reject_command(cbw);
                cur_sense_data.asc=ASC_LBA_OUT_OF_RANGE;
            }
            else if(!data_stage_ok(false,
                        (uint64_t)cur_cmd.count * cur_cmd.block_size)) {
                /* phase error sent */
            }
            else if(cur_cmd.count == 0) {
                /* a transfer length of 0 moves no data (SBC) */
                send_csw(UMS_STATUS_GOOD);
            }
            else {
                receive_block_data(cur_cmd.data[0],
                        MIN(WRITE_BUFFER_SIZE, cur_cmd.count*cur_cmd.block_size));
            }
            break;
#endif

#ifdef USB_STORAGE_SETS_CLOCK
        case SCSI_WRITE_BUFFER:
            if(cbw->command_block[1]==1 /* mode = vendor specific */
            && cbw->command_block[2]==0 /* buffer id = 0 */

            && cbw->command_block[3]==0x0c /* offset (3 bytes) */
            && cbw->command_block[4]==0
            && cbw->command_block[5]==0

            /* Some versions of itunes set the parameter list length to 0.
             * Technically it should be 0x0c, which is what libgpod sends */
            && cbw->command_block[6]==0 /* parameter list (3 bytes) */
            && cbw->command_block[7]==0
            && (cbw->command_block[8]==0 || cbw->command_block[8]==0x0c)

            && cbw->command_block[9]==0) {
                if(data_stage_ok(false, 12))
                    receive_time();
            }
            else
                reject_command(cbw);
            break;
#endif /* USB_STORAGE_SETS_CLOCK */

#if CONFIG_STORAGE_HAS(ATA)
    case SAT_ATA_PASSTHROUGH_12:
            if (cbw->command_block[1] == 0x08 &&
                cbw->command_block[2] == 0x0e &&
                cbw->command_block[4] == 0x01) {
                if (cbw->command_block[9] == 0xa1 ||
                    cbw->command_block[9] == 0xec) {
                    usb_storage_send_ata_identify();
                    break;
#ifdef HAVE_ATA_SMART
                } else if (cbw->command_block[9] == 0xb0) {
                    usb_storage_send_smart(cbw->command_block[3]);
                    break;
#endif
                }
            }
            send_csw(UMS_STATUS_FAIL);
            cur_sense_data.sense_key=SENSE_ILLEGAL_REQUEST;
            cur_sense_data.asc=ASC_INVALID_COMMAND;
            cur_sense_data.ascq=0;
            break;
    case SAT_ATA_PASSTHROUGH_16:
            if (cbw->command_block[1] == 0x08 &&
                cbw->command_block[2] == 0x0e &&
                cbw->command_block[6] == 0x01) {
                if (cbw->command_block[14] == 0xa1 ||
                    cbw->command_block[14] == 0xec) {
                    usb_storage_send_ata_identify();
                    break;
#ifdef HAVE_ATA_SMART
                } else if (cbw->command_block[14] == 0xb0) {
                    usb_storage_send_smart(cbw->command_block[4]);
                    break;
#endif
                }
            }
            send_csw(UMS_STATUS_FAIL);
            cur_sense_data.sense_key=SENSE_ILLEGAL_REQUEST;
            cur_sense_data.asc=ASC_INVALID_COMMAND;
            cur_sense_data.ascq=0;
            break;
#endif /* CONFIG_STORAGE_HAS(ATA) */
        default:
            logf("scsi unknown cmd %x",cbw->command_block[0x0]);
            reject_command(cbw);
            break;
    }
}

/* SET_CONFIGURATION now precedes the storage handover. Keep the first
 * CBW pending until all Rockbox clients have acknowledged/unmounted. This
 * avoids falsely reporting an absent disk to a fast host and, importantly,
 * prevents READ/WRITE commands from racing Rockbox filesystem users. The
 * OUT endpoint is not rearmed until this CBW has received its CSW. */
static void handle_scsi(struct command_block_wrapper* cbw)
{
    if(!usb_exclusive_storage()) {
        state = WAITING_FOR_STORAGE;
        return;
    }
    handle_scsi_ready(cbw);
}

static void usb_storage_notify_event(intptr_t data)
{
    (void)data;
    if(!receiving_commands()) {
        if(usb_exclusive_storage())
            start_receiving_commands();
        return;
    }
    if(state == WAITING_FOR_STORAGE && usb_exclusive_storage())
        handle_scsi((struct command_block_wrapper*)cbw_buffer);
}

/* Count data only, never the CBW or CSW. A short result must report the
 * untransferred bytes instead of claiming that the whole request succeeded. */
static void account_data_transfer(int dir, int status, int length)
{
    bool data_in = state == SENDING_RESULT || state == SENDING_BLOCKS;
    bool data_out = state == RECEIVING_BLOCKS;
#ifdef USB_STORAGE_SETS_CLOCK
    data_out |= state == RECEIVING_TIME;
#endif
    if(status == 0 && length > 0 &&
       ((data_in && dir == USB_DIR_IN) || (data_out && dir == USB_DIR_OUT)))
        cur_cmd.data_residue -= MIN(cur_cmd.data_residue, (unsigned int)length);
}

/* Check the data stage the device means to have, dev_len bytes in direction
 * dev_in, against the host's (BOT 6.7, the thirteen cases). The host gave
 * no room for the data, expects the other direction, or less of it (cases
 * 2, 3, 7, 8, 10, 13): answer with a phase error and no data, and return
 * false. A host that expects more (cases 5, 6, 11) gets the data, then
 * send_csw() ends the stage. dev_len 0 (cases 1, 4, 9) is always fine. */
static bool data_stage_ok(bool dev_in, uint64_t dev_len)
{
    if(dev_len == 0)
        return true;
    if(cur_cmd.data_length < dev_len || cur_cmd.data_in != dev_in) {
        logf("ums: phase error, host %u %s, device %llu %s",
             cur_cmd.data_length, cur_cmd.data_in ? "in" : "out",
             dev_len, dev_in ? "in" : "out");
        send_csw(UMS_STATUS_PHASE_ERROR);
        return false;
    }
    return true;
}

/* send_csw() halts the data pipe if the host still expects a data stage */
static void reject_command(const struct command_block_wrapper *cbw)
{
    (void)cbw;
    cur_sense_data.sense_key = SENSE_ILLEGAL_REQUEST;
    cur_sense_data.asc = ASC_INVALID_COMMAND;
    cur_sense_data.ascq = 0;
    send_csw(UMS_STATUS_FAIL);
}

static void send_block_data(void *data,int size)
{
    usb_drv_send_nonblocking(EP_IN, data,size);
    state = SENDING_BLOCKS;
}

static void send_command_result(void *data,int size)
{
    if(size == 0) {             /* e.g. allocation length 0: no data stage */
        send_csw(UMS_STATUS_GOOD);
        return;
    }
    if(!data_stage_ok(true, size))
        return;
    usb_drv_send_nonblocking(EP_IN, data,size);
    state = SENDING_RESULT;
}

#ifdef USB_STORAGE_SETS_CLOCK
static void receive_time(void)
{
    usb_drv_recv_nonblocking(EP_OUT, tb.transfer_buffer, 12);
    out_data = true;
    state = RECEIVING_TIME;
}
#endif /* USB_STORAGE_SETS_CLOCK */

static void receive_block_data(void *data,int size)
{
    usb_drv_recv_nonblocking(EP_OUT, data, size);
    out_data = true;
    state = RECEIVING_BLOCKS;
}

static void send_csw(int status)
{
    /* A failed WRITE may leave EP_OUT armed for more data. Drop it before
     * the halt below and the CBW receive at the end. */
    if(out_data) {
#ifdef USB_HAS_RESET_ENDPOINT
        usb_drv_reset_endpoint(EP_OUT, false);
#endif
        out_data = false;
    }
    /* The host expected more data than was moved (BOT 6.7.2 cases 4 and 5,
     * 6.7.3 cases 9 and 11). Unless a short packet already ended the data
     * stage, the host is still reading or writing data: halt that pipe, or
     * it takes this CSW for data, or keeps sending, and waits for ever. The
     * host clears the halt and then reads the CSW queued behind it. */
    if(cur_cmd.data_residue) {
        unsigned int moved = cur_cmd.data_length - cur_cmd.data_residue;
        unsigned int mps = usb_drv_port_speed() ? 512 : 64;

        if(!cur_cmd.data_in)
            usb_drv_stall(EP_OUT, true, false);
        else if(moved % mps == 0)
            usb_drv_stall(EP_IN, true, true);
    }

    tb.csw->signature = htole32(CSW_SIGNATURE);
    tb.csw->tag = cur_cmd.tag;
    tb.csw->data_residue = htole32(cur_cmd.data_residue);
    tb.csw->status = status;

    usb_drv_send_nonblocking(EP_IN, tb.csw,
            sizeof(struct command_status_wrapper));
    state = WAITING_FOR_CSW_COMPLETION_OR_COMMAND;
    //logf("CSW: %X",status);
    /* Already start waiting for the next command */
    usb_drv_recv_nonblocking(EP_OUT, cbw_buffer, MAX_CBW_SIZE);
    /* The next completed transfer will be either the CSW one
     * or the new command */

    if(status == UMS_STATUS_GOOD) {
        cur_sense_data.sense_key=0;
        cur_sense_data.information=0;
        cur_sense_data.asc=0;
        cur_sense_data.ascq=0;
    }
}

static void copy_padded(char *dest, char *src, int len)
{
    for (int i = 0; i < len; i++) {
        if (src[i] == '\0') {
            memset(&dest[i], ' ', len - i);
            return;
        }
        dest[i] = src[i];
    }
}

/* build SCSI INQUIRY */
static void fill_inquiry(int lun)
{
    (void)lun;  /* not used with one drive */
    struct storage_info info;
    memset(tb.inquiry, 0, sizeof(struct inquiry_data));
    lun_get_info(lun,&info);
    copy_padded(tb.inquiry->VendorId,info.vendor,sizeof(tb.inquiry->VendorId));
    copy_padded(tb.inquiry->ProductId,info.product,sizeof(tb.inquiry->ProductId));
    copy_padded(tb.inquiry->ProductRevisionLevel,info.revision,sizeof(tb.inquiry->ProductRevisionLevel));

    tb.inquiry->DeviceType = DIRECT_ACCESS_DEVICE;
    tb.inquiry->AdditionalLength = 0x1f;
//    memset(tb.inquiry->Reserved, 0, sizeof(tb.inquiry->Reserved)); // Redundant
    tb.inquiry->Versions = 4; /* SPC-2 */
    tb.inquiry->Format = 2; /* SPC-2/3 inquiry format */

    tb.inquiry->DeviceTypeModifier = DEVICE_REMOVABLE;
}

#ifdef USB_STATS
/* Where the time of a session goes: in here, or waiting for the next call */
static void usb_storage_transfer_complete(int ep,int dir,int status,int length)
{
    unsigned long t = usec_timer();

    if (us_stat.started)
        us_wait(t);
    transfer_complete(ep, dir, status, length);
    if (us_stat.started)
    {
        unsigned long end = usec_timer();

        us_add(&us_stat.handler, end - t);
        us_stat.t_exit = end;
        us_stat.exit_kind = state == RECEIVING_BLOCKS ? 0 :
                            state == SENDING_BLOCKS ? 1 : 2;
    }
}
#endif

struct usb_class_driver usb_cdrv_storage = {
    .needs_exclusive_storage = true,
    .needs_cpu_boost = true,
    .config = 1,
    .ep_allocs_size = ARRAYLEN(ep_allocs),
    .ep_allocs = ep_allocs,
    .set_first_interface = usb_storage_set_first_interface,
    .get_config_descriptor = usb_storage_get_config_descriptor,
    .init_connection = usb_storage_init_connection,
    .init = usb_storage_init,
    .disconnect = usb_storage_disconnect,
    .transfer_complete = usb_storage_transfer_complete,
    .control_request = usb_storage_control_request,
    .notify_event = usb_storage_notify_event,
#ifdef HAVE_HOTSWAP
    .notify_hotswap = usb_storage_notify_hotswap,
#endif
};
