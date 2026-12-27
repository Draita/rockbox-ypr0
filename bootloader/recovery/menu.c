/* Recovery: buttons, the list to choose from, switch off after a minute */
#include "recovery.h"
#ifdef YPR0N_USB_HW
#include "usb.h"
#endif

/** Buttons **/

static volatile int pressed;        /* since the last look */
static volatile int unfed;          /* ticks */

/* Each button by itself, so that a stuck one doesn't block the others. A press
 * is: up, down, up again, each for 50 ms, so it counts when it is let go. That
 * leaves out most of what a floating pin does. */
void button_tick(void)
{
    static struct { unsigned char down, ticks, step; } keys[9];
    int now = button_read_device();

    for (unsigned int i = 0; i < ARRAYLEN(keys); i++)
    {
        if (keys[i].down != (now >> i & 1))
        {
            keys[i].down ^= 1;
            keys[i].ticks = 0;
        }
        else if (++keys[i].ticks == DEBOUNCE &&
                 keys[i].down == (keys[i].step & 1) && ++keys[i].step == 3)
        {
            keys[i].step = 1;       /* it is up */
            pressed |= 1 << i;
        }
    }

    /* As the watchdog, but also if that should not run */
    if (++unfed > HANG_TIME * HZ)
    {
        ramlog_puts("menu: hangs, restart");
        system_reboot();
    }
}

void feed(void)
{
    unfed = 0;
    if (REG16(WDOG1_BASE_ADDR) & (1 << 2))  /* it runs */
        wdt_feed();
}

/* The buttons that were pressed, 0 after `ticks` */
int wait_button(int ticks)
{
    long end = current_tick + ticks;

    while (1)
    {
        int oldlevel = disable_irq_save();
        int keys = pressed;
        pressed = 0;
        restore_irq(oldlevel);

        feed();
        if (keys || !TIME_BEFORE(current_tick, end))
            return keys;
        sleep(1);
    }
}

void NORETURN_ATTR switch_off(void)
{
    show_page("Switch off", "Switching off...");
#ifdef YPR0N_USB_HW
    usb_drive_stop();
#endif
    set_marker(STEP_NONE);
    power_off();
    while (1);
}

/** Menu **/

const char * const items[] =
    { "Rockbox, no Linux",
#ifdef YPR0N_USB_HW
      "USB Drive",
#endif
      "What went wrong", "LightROM", "Switch off" };

const char *why_menu;
const char *open_why;

#define ITEM_Y(i)       (56 + (i) * 32)
#define ITEM_HEIGHT     28
#define COUNT_Y         218

static void draw_item(int i, int selected)
{
    draw_line(ITEM_Y(i), ITEM_HEIGHT, items[i], i == selected);
}
/* Switches off when nobody chooses, as the buttons may not work: that
 * always ends. A restart would need Power held. */
/* MENU_MAX counts from here: the start, or the last time a PC had the card.
 * Not from entering the menu: a cable that bounces does that all the time. */
long max_since;

int menu(void)
{
    int selected = 0, shown = -1;
    long last = current_tick;

    draw_page("START MENU", "");
    for (unsigned int i = 0; i < ARRAYLEN(items); i++)
        draw_item(i, selected);
    if (why_menu)
        draw_why(35, why_menu);
    con_big(6, 240, 2, "Up/Down, then the");
    con_big(6, 260, 2, "middle or Power");
    send(0, LCD_HEIGHT);
    draw_pins();
    int pins = button_read_device();

    while (1)
    {
        if (current_tick - max_since >= MENU_MAX * HZ)
        {
            ramlog_puts("menu: on for too long");
            return ITEM_OFF;
        }
#ifdef YPR0N_USB_HW
        /* A PC plugged in while we wait: the USB Drive opens by itself.
         * Before the countdown: it is not for who has a PC connected. */
        if (usb_drive_pc_here())
        {
            open_why = "A PC was connected";
            return ITEM_USB;
        }
        /* Nor while the card is checked after a PC */
        if (!usb_ypr0n_is_off())
            last = current_tick;
#endif

        int left = MENU_TIME - (current_tick - last) / HZ;
        if (left <= 0)
        {
            ramlog_puts("menu: nobody chose");
            return ITEM_OFF;
        }
        if (left != shown)
        {
            char text[COLUMNS + 1];
            snprintf(text, sizeof (text), "Switch off in %d s", left);
            draw_line(COUNT_Y, LINE, text, false);
            send(COUNT_Y, LINE);
            shown = left;
        }

        int now = button_read_device();
        if (now != pins)
        {
            pins = now;
            draw_pins();
        }

        int keys = wait_button(HZ/10);
        if (!keys)
            continue;
        last = current_tick;
        if (keys & (BUTTON_SELECT | BUTTON_POWER))
        {
            open_why = "You chose it";
            return selected;
        }
        if (keys & (BUTTON_UP | BUTTON_DOWN))
        {
            int old = selected, n = ARRAYLEN(items);
            selected = (selected + (keys & BUTTON_UP ? n - 1 : 1)) % n;
            draw_item(old, selected);
            send(ITEM_Y(old), ITEM_HEIGHT);
            draw_item(selected, selected);
            send(ITEM_Y(selected), ITEM_HEIGHT);
        }
    }
}
