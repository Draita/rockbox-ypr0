/* Recovery: the card as a drive for a PC, from the start menu. Only in a build
 * with -DYPR0N_USB (see docs/YPR0-NATIVE.md). The stack and the driver are
 * usb-ypr0n.c and firmware/usbstack. The controller runs only between
 * usb_drive_start() and usb_drive_stop(). */
#include "recovery.h"
#include "usb.h"

#ifdef YPR0N_USB_HW

#define TYPE_CHARGER    0x40    /* usb-ypr0n.c, the cable detector's answer */

static bool inited;

void usb_drive_start(void)
{
    if (inited)
        return;
    inited = true;
    i2c_radio_init();               /* the cable detector is on that bus */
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
