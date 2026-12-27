/* Recovery: which way to go at start, and main() */
#include "recovery.h"

/* Our loader leaves hand-over data. MBoot has its page table there. */
bool from_linux;

static bool middle_held(void)
{
    int held = 0;

    for (int i = 0; i < 10; i++)
    {
        sleep(HZ/100);
        held += !!(button_read_device() & BUTTON_SELECT);
    }
    return held > 5;
}

/* The guard's marker says MENU at a normal start. Anything else: the last
 * start failed. */
static bool normal_start(void)
{
    volatile uint32_t *m = MARKER;

    return m[0] == MARKER_MAGIC && m[3] == ~(m[0] ^ m[1] ^ m[2]) &&
           m[2] == STEP_MENU;
}

int main(void)
{
    system_init();
    from_linux = loader_info_get() != NULL;
    feed();
    ramlog_printf("menu: started %s", from_linux ? "from Linux" : "before Linux");
    /* For the report of a crash; system_exception_wait() sends it */
    con_init((void *)FRAME, FRAME_STRIDE, 24);

    iomux_set(PAD_AUD3_BB_FS, IOMUX_ALT4, IOMUX_KEEP);
    gpio_mute(true);
    button_init_device();

    kernel_init();
    i2c_init();
    power_init();
    enable_irq();
    adc_init();
    tick_add_task(button_tick);

    /* The way over SPI, the same in both places. The panel's memory is filled
     * before the display goes on. */
    memset((void *)FRAME, 0, FRAME_BYTES);
    backlight_hw_dark(true);    /* a panel in reset is white */
    bool screen = panel_setup(false);
    send(0, LCD_HEIGHT);
    screen = panel_display_on() && screen;
    backlight_hw_dark(false);
    ramlog_printf("menu: screen %s", screen ? "on" : "FAILED");

    /* After MBoot straight to Rockbox. The menu is for the middle button, a
     * start that failed, and when Rockbox can't be started. */
    if (!from_linux && normal_start() && !middle_held())
        start_rockbox();
    else
        why_menu = from_linux ? "Started from Linux" :
                   normal_start() ? "Middle button held" : "Last start failed";

#ifdef YPR0N_USB_HW
    /* Something is wrong with the start (the guard says so, or no card, or no
     * good rockbox.r0n): the USB Drive opens by itself in place of LightROM,
     * so that the card can be put right from a PC. The middle button goes to
     * the menu; the guard's marker is not touched here, so a hang in the USB
     * Drive is a failed start for the guard like any other: the second one
     * ends in LightROM. */
    if (native_failed || (!from_linux && !normal_start()))
    {
        ramlog_printf("menu: USB Drive by itself, %s", why_menu);
        usb_drive_run(why_menu);
    }
#endif

    /* A few times at most: then something keeps pressing buttons */
    for (int i = 0; i < 10; i++)
    {
        int choice = menu();

        ramlog_printf("menu: %s", items[choice]);
#ifdef YPR0N_USB_HW
        if (choice == ITEM_USB)
        {
            usb_drive_run(open_why);
            i--;            /* not a try at a start */
            continue;
        }
#endif
        if (choice == ITEM_LIGHTROM)
            break;
        if (choice == ITEM_OFF)
            switch_off();
        if (choice == ITEM_WHY)
            what_went_wrong();
        else
        {
            start_rockbox();
#ifdef YPR0N_USB_HW
            if (native_failed)      /* the same reasons as at the start */
                usb_drive_run(why_menu);
#endif
        }
    }
    start_lightrom();
}
