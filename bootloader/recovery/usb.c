/* Recovery: the card as a drive for a PC, from the start menu. Only in a build
 * with -DYPR0N_USB (see docs/YPR0-NATIVE.md). The stack and the driver are
 * usb-ypr0n.c and firmware/usbstack. The controller runs only between
 * usb_drive_start() and usb_drive_stop(). */
#include "recovery.h"
#include "usb.h"

#ifdef YPR0N_USB_HW

#include "sd.h"
#include "storage.h"
#include "disk_cache.h"

#define TYPE_PC         0x04    /* usb-ypr0n.c, the cable detector's answer */
#define TYPE_CHARGER    0x40

static bool inited;
static bool radio_up;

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

    if (!gpio_read(1, 26))
    {
        pc_came = asked = false;
        return USB_NO_CABLE;
    }
    if (usb_detect() == USB_INSERTED)
    {
        pc_came = true;
        return USB_CONNECTED;
    }
    if (pc_came)
        return USB_EJECTED;             /* the PC let go, cable still in */
    if (!asked)
    {
        type = i2c_cable_type();        /* once per cable, not each call */
        asked = true;
    }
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

    /* The card is started here, as Rockbox does at boot; the menu never
     * needed it before. Only when the screen opens. The card's driver
     * takes a disk cache buffer to start, so its one-time init goes first. */
    static bool card_up;
    if (!card_up)
    {
        dc_init();
        storage_init();     /* once: a second init panics */
        card_up = true;
    }
    if (!sd_present(IF_MD(0)))
    {
        show_page("USB Drive", "No card in\nthe player.\n\n"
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
                     status, sd_readonly(IF_MD(0)) ? "Read only" : "Read and write",
                     why, "Unplug to go back");
            show_page("USB Drive", text);
            ramlog_printf("usb: screen, %s", status);
            last = st;
            drawn = true;
        }
        sleep(HZ/5);
    }
    ramlog_puts("usb: back to the menu");
}

/* Before Rockbox or LightROM. Not final before the menu: only this one. */
void usb_drive_stop(void)
{
    if (!inited)
        return;
    /* Controller stopped, DMA off, gates as ccm_gate() counted them.
     * CSCMR1 bit 26 stays cleared (docs/YPR0-NATIVE.md, audited). */
    usb_ypr0n_final_stop();
    usb_enable(false);
    ramlog_puts("usb: drive stopped");
}

#endif /* YPR0N_USB_HW */
