/* Recovery: the screen, sent over SPI from the frame buffer */
#include "recovery.h"


void send(int y, int height)
{
    if (!panel_write_rect((uint8_t *)FRAME + y * FRAME_STRIDE, FRAME_STRIDE,
                          0, y, LCD_WIDTH, height))
        ramlog_puts("menu: SPI timed out");
}

/* One line across the screen, not sent yet */
void draw_line(int y, int height, const char *text, bool invert)
{
    memset((char *)FRAME + y * FRAME_STRIDE, invert ? 0xff : 0,
           height * FRAME_STRIDE);
    con_big_invert(6, y + (height - 16) / 2, 2, text, invert);
}

void draw_page(const char *title, const char *text)
{
    char line[COLUMNS + 1];

    memset((char *)FRAME, 0, FRAME_BYTES);
    con_big(6, 8, 2, title);
    memset((char *)FRAME + 30 * FRAME_STRIDE, 0xff, 2 * FRAME_STRIDE);

    for (int y = 44; *text && y <= LCD_HEIGHT - 16; y += LINE)
    {
        int n = 0;
        for (; *text && *text != '\n'; text++)
            if (n < COLUMNS)
                line[n++] = *text;
        line[n] = 0;
        con_big(6, y, 2, line);
        if (*text)
            text++;
    }
}

void show_page(const char *title, const char *text)
{
    ramlog_printf("menu: page %s", title);
    draw_page(title, text);
    send(0, LCD_HEIGHT);
}

/* One short line of our own for a reason; the full text is on What went wrong */
static const char *short_reason(const char *text)
{
    static const struct { const char *in, *out; } known[] = {
        { "damaged", "Rockbox is damaged" },
        { "Not on the SD card", "Rockbox is missing" },
        { "No SD card", "No SD card" },
        { "The SD card can't", "Card can't be read" },
        { "Middle button held", "Middle button held" },
        { "Last start failed", "Last start failed" },
        { "Started from Linux", "Started from Linux" },
    };

    for (unsigned int i = 0; i < ARRAYLEN(known); i++)
        for (const char *t = text; *t; t++)
            if (!strncmp(t, known[i].in, strlen(known[i].in)))
                return known[i].out;
    return "Start failed";
}

void draw_why(int y, const char *text)
{
    con_big(6, y, 2, short_reason(text));
}

/* For finding dead buttons: what the pins read now (0 = pressed, Power 1) and
 * how they are set up. Two small lines at the bottom. */
#define PINS_Y          284
void draw_pins(void)
{
    static const uint16_t pads[] = { 0x3a8, 0x3b0, 0x3b4, 0x3b8 };
    char text[41];
    int len = 0;

    memset((char *)FRAME + PINS_Y * FRAME_STRIDE, 0, 32 * FRAME_STRIDE);
    snprintf(text, sizeof (text), "U%d D%d M%d L%d R%d B%d u%d m%d P%d",
             gpio_read(3, 9), gpio_read(3, 8), gpio_read(3, 5),
             gpio_read(2, 28), gpio_read(3, 7), gpio_read(2, 29),
             gpio_read(2, 30), gpio_read(2, 31), gpio_read(2, 16));
    con_big(6, PINS_Y, 1, text);
    for (unsigned int i = 0; i < ARRAYLEN(pads); i++)
        len += snprintf(text + len, sizeof (text) - len, "%lx/%lx ",
                (unsigned long)REG32(IOMUXC_BASE_ADDR + pads[i] - 0x260),
                (unsigned long)REG32(IOMUXC_BASE_ADDR + pads[i]));
    con_big(6, PINS_Y + 10, 1, text);
    snprintf(text, sizeof (text), "dir %lx  %s",
             (unsigned long)REG32(GPIO3_BASE_ADDR + 0x04),
             from_linux ? "from LightROM" : "before Linux");
    con_big(6, PINS_Y + 20, 1, text);
    send(PINS_Y, 32);
}
