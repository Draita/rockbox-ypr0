/* Recovery: the start marker, LightROM and check and start Rockbox */
#include "recovery.h"
#include "native-start.h"

void set_marker(uint32_t step)
{
    volatile uint32_t *m = MARKER;
    uint32_t count = 0;

    if (m[0] == MARKER_MAGIC && m[3] == ~(m[0] ^ m[1] ^ m[2]))
        count = m[1];
    m[0] = 0;
    m[1] = count;
    m[2] = step;
    m[3] = ~(MARKER_MAGIC ^ count ^ step);
    m[0] = MARKER_MAGIC;
}

/* MBoot's own pin (0xf4c): with external power it doesn't want Power held */
static bool external_power(void)
{
    return gpio_read(1, 26);
}

void NORETURN_ATTR start_lightrom(void)
{
#ifdef YPR0N_USB_HW
    usb_drive_stop();  /* at once: the controller writes by itself */
#endif
    if (!external_power())
    {
        show_page("LightROM", "Now hold the\nPOWER button, until\n"
                  "the logo shows.\n\n"
                  "If you don't, the\nplayer switches off\nin 20 seconds.");
        /* As it is now: one that is stuck will do */
        for (int i = 0, held = 0; i < POWER_TIME * 20 && held < 6; i++)
        {
            feed();
            held = external_power() ||
                   (button_read_device() & BUTTON_POWER) ? held + 1 : 0;
            sleep(HZ/20);
        }
    }
    show_page("LightROM", "Restarting...\n\nKeep holding POWER\n"
              "until the logo\nshows.");
    ramlog_puts("menu: restart for LightROM");
    set_marker(STEP_LINUX);
    system_reboot();
    while (1);
}

bool native_failed;

void start_rockbox(void)
{
    const char *bad = NULL;
    int mv = 0;

    native_failed = false;
    show_page("Rockbox", "Loading...");
    set_marker(STEP_LOADING);
    if (!pmu_identified())
        bad = "The power chip\ndoesn't answer.";
    else if (external_power() || power_input_status() != POWER_INPUT_NONE)
    {
        bad = "Unplug the cable to\nstart Rockbox.";
        native_failed = true;       /* chosen with a cable in: the USB Drive */
    }
    else if ((mv = adc_read(ADC_BATTERY) * ADC_BATTERY_MV) < MIN_BATTERY ||
             mv > 4400)
        bad = "The battery is too\nlow. Charge it\nfirst.";
    ramlog_printf("menu: battery %d mV", mv);
    if (!bad)
    {
#ifdef YPR0N_USB_HW
        /* The controller writes to memory by itself, and the check of the
         * card has its maps where the file is loaded */
        if (!usb_drive_stop())
            system_reboot();
#endif
        bad = native_start();
        native_failed = bad != NULL;
    }
    set_marker(STEP_MENU);
    why_menu = bad;

    ramlog_printf("menu: not started: %s", bad);
#ifdef YPR0N_USB_HW
    if (native_failed)
        return;     /* main() opens the USB Drive with this reason, no page */
#endif
    char text[200];
    snprintf(text, sizeof (text), "Not started.\n\n%s\n\n\nPress any button", bad);
    show_page("Rockbox", text);
    wait_button(0);     /* forget what was pressed meanwhile */
    wait_button(PAGE_TIME * HZ);
}

/* The reason the menu showed, and the start marker's step and count */
void what_went_wrong(void)
{
    volatile uint32_t *m = MARKER;
    bool valid = m[0] == MARKER_MAGIC && m[3] == ~(m[0] ^ m[1] ^ m[2]);
    char info[40], text[200];

    if (valid)
        snprintf(info, sizeof (info), "Step %lu, count %lu",
                 (unsigned long)m[2], (unsigned long)m[1]);
    else
        snprintf(info, sizeof (info), "The start marker is not valid");
    snprintf(text, sizeof (text), "%s\n\n%s", why_menu ? why_menu : "", info);
    show_page("What went wrong", text);
    wait_button(0);
    wait_button(PAGE_TIME * HZ);
}
