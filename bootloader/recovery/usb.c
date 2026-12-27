/* Recovery: the card as a drive for a PC, from the start menu. Only in a build
 * with -DYPR0N_USB (see docs/YPR0-NATIVE.md). The stack and the driver are
 * usb-ypr0n.c and firmware/usbstack. The controller runs only between
 * usb_drive_start() and usb_drive_stop(). */
#include "recovery.h"
#include "usb.h"

#ifdef YPR0N_USB_HW

#include "sd.h"
#include "storage.h"
#include "file.h"
#include "fat.h"
#include "guarded_writes.h"
#include "buflib.h"
#include "core_alloc.h"

#define TYPE_PC         0x04    /* usb-ypr0n.c, the cable detector's answer */
#define TYPE_CHARGER    0x40
#define STOP_TIME       25      /* seconds; the check of the card has 20 */

static bool inited;
static bool stopped;            /* by usb_drive_stop(), for good */
static bool radio_up;

#ifdef HAVE_GUARDED_WRITES
/* What apps/main.c does for Rockbox. The PC writes only through the guard: a
 * card that has trouble, or has no allow-writes, is a read only drive. */
static bool guard_started;
static char ro_line[40];            /* shown on the screen: why it is read only */

/* The guard's memory (maps, a copy of the FAT) comes from core_alloc(), which
 * the menu never started. Memory of the menu's own 8 MB, see GUARD_HEAP_BASE
 * in imx37.h. It is not needed after sdguard_finish(), and nothing is loaded
 * before that. A card which needs more is a read only drive. */
#define GUARD_MEM       GUARD_HEAP_BASE
#define GUARD_MEM_SIZE  (GUARD_HEAP_END - GUARD_HEAP_BASE)
/* The map is in imx37.h. The guard's memory may overlap nothing else that is
 * alive: not the image and .bss (boot.lds), not the frame buffer, the vectors
 * or the page tables; and it may overlap the place of a file from the card
 * only (nothing is loaded until the guard is finished). */
_Static_assert(GUARD_HEAP_BASE >= IMAGE_BASE + IMAGE_MAX_SIZE - 0x100000 &&
               GUARD_HEAP_BASE <= LOAD_BASE, "guard memory: start");
_Static_assert(GUARD_HEAP_END <= LOAD_BASE + LOAD_MAX, "guard memory: end, load area");
_Static_assert(GUARD_HEAP_END <= FRAME_BASE, "guard memory: end, frame buffer");
_Static_assert(GUARD_HEAP_END <= VECTORS_BASE, "guard memory: end, vectors");
extern struct buflib_context core_ctx;

void sdguard_progress(void)
{
    feed();
}

void sdguard_stopped(void)
{
    ramlog_puts("usb: writing is off");
}

bool sdguard_allowed(void)
{
    return file_exists(ROCKBOX_DIR "/allow-writes");
}

/* After native_storage_start(): the same start as Rockbox's allow_writes() */
static void guard_start(void)
{
    if (guard_started)
        return;
    guard_started = true;
    buflib_init(&core_ctx, (void *)GUARD_MEM, GUARD_MEM_SIZE);
    if (disk_mount_all() <= 0 || !sdguard_allowed())
        return;
    const char *why = sdguard_start();
    if (why)
    {
        ramlog_printf("usb: read only, %s", why);
        /* The check's maps (5 bits for each cluster) and one buffer have to
         * fit in GUARD_MEM_SIZE: say how big a card still can be written. */
        if (!strcmp(why, "there is not enough memory"))
        {
            unsigned long cs = fat_get_cluster_size(IF_MV(0));
            unsigned long maxc = (GUARD_MEM_SIZE - 72 * 1024) / 5 * 8;
            unsigned long gb = cs ? (unsigned long)((uint64_t)maxc * cs / 1000000000) : 0;
            snprintf(ro_line, sizeof (ro_line), "Read only, card too big\n(up to %lu GB)", gb);
            ramlog_printf("usb: %lu kB clusters, %lu GB at most", cs / 1024, gb);
        }
    }
    else if (!fat_guard_started())
        sdguard_stop("the card is not what it seemed");
}
#endif

/* The cable detector is on the radio's I2C bus; no USB controller needed */
static void cable_bus(void)
{
    if (!radio_up)
    {
        i2c_radio_init();
        radio_up = true;
    }
}

/* Menu, without USB: a PC has been plugged in since the last look and it is
 * not a charger. Asked once per cable, and not again until it is out. */
bool usb_drive_pc_here(void)
{
    static bool cable, known, opened;
    static long since;
    static int type;

    /* A dropout of the cable: the PC still has the drive, or has it again */
    if (usb_detect() == USB_INSERTED)
        return true;

    if (!gpio_read(1, 26))
    {
        cable = known = opened = false;
        return false;
    }
    if (!cable)
    {
        cable = true;
        known = false;
        since = current_tick;
    }
    if (!known)
    {
        cable_bus();
        type = i2c_cable_type();
        if (type == TYPE_PC || type == TYPE_CHARGER ||
            TIME_AFTER(current_tick, since + 2*HZ))
            known = true;       /* after 2 s it is not going to say more */
    }
    if (known && type == TYPE_PC && !opened)
    {
        opened = true;
        return true;
    }
    return false;
}

void usb_drive_start(void)
{
    if (inited)
        return;
    inited = true;
    cable_bus();
    usb_init();
    usb_start_monitoring();
}

enum usb_drive usb_drive_state(void)
{
    static bool pc_came, asked;
    static int type;
    static long since;

    /* First, as the cable thread leaves out short dropouts of the cable */
    if (usb_detect() == USB_INSERTED)
    {
        pc_came = true;
        return USB_CONNECTED;
    }
    if (!gpio_read(1, 26))
    {
        pc_came = asked = false;
        return USB_NO_CABLE;
    }
    if (pc_came)
        return USB_EJECTED;             /* the PC let go, cable still in */
    if (!asked)
    {
        asked = true;
        since = current_tick;
        type = 0;
    }
    /* Right after plugging in the detector doesn't know yet: up to 2 s */
    if (type != TYPE_PC && type != TYPE_CHARGER &&
        TIME_BEFORE(current_tick, since + 2*HZ))
        type = i2c_cable_type();
    return type == TYPE_CHARGER ? USB_CHARGER : USB_WAITING;
}

/* The screen: what the PC sees, and why the menu opened it. Back to the menu
 * when the cable is out or the PC has let go of the drive. The cable thread
 * switches the controller off then; nothing here starts it again. */
void usb_drive_run(const char *why)
{
    char text[200];
    bool seen = false;
    enum usb_drive last = USB_NO_CABLE;
    bool drawn = false;
    long idle = current_tick;

    if (stopped)
    {
        show_page("USB Drive", "Restart the player");
        ramlog_puts("usb: stopped before, restart needed");
        wait_button(0);
        wait_button(PAGE_TIME * HZ);
        return;
    }

    /* The card is started here, as Rockbox does at boot; the menu never
     * needed it before. Only when the screen opens. The card's driver
     * takes a disk cache buffer to start, so its one-time init goes first. */
    native_storage_start();
#ifdef HAVE_GUARDED_WRITES
    /* Rockbox doesn't write below this either, see battery_level_safe() */
    bool low = adc_read(ADC_BATTERY) * ADC_BATTERY_MV <= MIN_WRITE;
    if (low)
        sdguard_stop("the battery is low");
    else if (sd_present(IF_MD(0)))
        guard_start();
#endif
    if (!sd_present(IF_MD(0)))
    {
        show_page("USB Drive", "No SD card\n\n"
                  "Put one in, then\nchoose it again.\n\n"
                  "Press any button");
        ramlog_puts("usb: no card");
        wait_button(0);
        wait_button(PAGE_TIME * HZ);
        return;
    }

    usb_drive_start();
    while (1)
    {
        feed();
        enum usb_drive st = usb_drive_state();

        if (st != USB_NO_CABLE)
            seen = true;
        if (seen && (st == USB_NO_CABLE || st == USB_EJECTED))
            break;
        if (!drawn || st != last)
        {
            const char *status =
                st == USB_CONNECTED ? "Connected" :
                st == USB_CHARGER ? "Charger, no PC" :
                st == USB_NO_CABLE ? "Plug in the PC" : "Waiting for PC";
            snprintf(text, sizeof (text), "%s\n\n%s\n\nWhy opened:\n%s\n\n%s",
                     status, sd_readonly(IF_MD(0)) ? (low ? "Low batt, read only" :
                                                    ro_line[0] ? ro_line : "Read only")
                                                   : "Read and write",
                     why, st == USB_CONNECTED ? "Unplug to go back"
                          : "Plug in the USB\ncable. Middle: menu");
            show_page("USB Drive", text);
            ramlog_printf("usb: screen, %s", status);
            last = st;
            drawn = true;
        }
        /* The middle button is the menu; a minute without cable or button
         * is the same switch off as in the menu */
        int keys = wait_button(HZ/5);
        if (st != USB_CONNECTED && (keys & BUTTON_SELECT))
        {
            ramlog_puts("usb: middle button, back to the menu");
            return;
        }
        if (keys || (st != USB_NO_CABLE && st != USB_CHARGER))
            idle = current_tick;
        if (usb_exclusive_storage())    /* a PC has configured us */
            max_since = current_tick;
        if (st != USB_CONNECTED &&
            (!TIME_BEFORE(current_tick, idle + MENU_TIME * HZ) ||
             current_tick - max_since >= MENU_MAX * HZ))
        {
            ramlog_puts("usb: nobody came");
            switch_off();
        }
    }
    ramlog_puts("usb: back to the menu");
}

/* Before Rockbox or LightROM. Not final before the menu: only this one.
 * False: it didn't stop in time. Then only a restart or switching off is
 * left, as the memory where a file is loaded is still in use. */
bool usb_drive_stop(void)
{
    bool off = true;

    if (inited)
    {
        /* The USB thread does it: the controller stopped, DMA off, gates as
         * ccm_gate() counted them, and the check of the card if a PC wrote.
         * CSCMR1 bit 26 stays cleared (docs/YPR0-NATIVE.md, audited). */
        long end = current_tick + STOP_TIME * HZ;

        stopped = true;
        usb_ypr0n_final_stop();
        off = usb_ypr0n_is_off();
        if (!off)
            show_page("USB Drive", "Checking card");
        while (!off && TIME_BEFORE(current_tick, end))
        {
            feed();
            sleep(HZ/20);
            off = usb_ypr0n_is_off();
        }
        ramlog_puts(off ? "usb: drive stopped" : "usb: does not stop");
    }
#ifdef HAVE_GUARDED_WRITES
    /* Also if the controller never started: the guard's memory is the place
     * where the file from the card is loaded next */
    if (guard_started)
        sdguard_finish();       /* before Rockbox or LightROM starts */
#endif
    return off;
}

#endif /* YPR0N_USB_HW */
