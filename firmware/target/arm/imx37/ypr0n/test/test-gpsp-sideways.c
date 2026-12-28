/* PC test of gpSP "Screen: sideways" (apps/plugins/gpsp/sideways.h).
 * gcc -O2 -o t test-gpsp-sideways.c && ./t */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../../../../apps/plugins/gpsp/sideways.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void)
{
    /* mapping: ends, range, never going back, every source line and column used */
    CHECK(sw_src_x(0, 0) == 239 && sw_src_x(319, 0) == 0);
    CHECK(sw_src_y(0) == 0 && sw_src_y(239) == 159);
    static char usedx[240], usedy[160];
    for (unsigned py = 0; py < SW_H; py++)
    {
        CHECK(sw_src_x(py, 0) < 240);
        usedx[sw_src_x(py, 0)] = 1;
        if (py) CHECK(sw_src_x(py, 0) <= sw_src_x(py - 1, 0));
    }
    for (unsigned px = 0; px < SW_W; px++)
    {
        CHECK(sw_src_y(px) < 160);
        usedy[sw_src_y(px)] = 1;
        if (px) CHECK(sw_src_y(px) >= sw_src_y(px - 1));
    }
    for (int i = 0; i < 240; i++) CHECK(usedx[i]);
    for (int i = 0; i < 160; i++) CHECK(usedy[i]);

    /* low: 160 columns, every one on two rows */
    CHECK(sw_src_x(319, 1) == 0 && sw_src_x(0, 1) == 238);
    for (unsigned py = 0; py < SW_H; py += 2)
    {
        CHECK(sw_src_x(py, 1) == sw_src_x(py + 1, 1));
        if (py) CHECK(sw_src_x(py, 1) < sw_src_x(py - 1, 1));
    }

    /* buttons: d-pad turned, everything else kept */
    CHECK(sw_pad(1u << SW_LEFT, 0)  == 1u << SW_UP);
    CHECK(sw_pad(1u << SW_RIGHT, 0) == 1u << SW_DOWN);
    CHECK(sw_pad(1u << SW_UP, 0)    == 1u << SW_RIGHT);
    CHECK(sw_pad(1u << SW_DOWN, 0)  == 1u << SW_LEFT);
    CHECK(sw_pad(1u << SW_UP | 1u << SW_LEFT, 0) == (1u << SW_RIGHT | 1u << SW_UP));
    unsigned other = 0xFFFFu & ~(0xFu << SW_UP);
    CHECK(sw_pad(other, 0) == other);
    CHECK(sw_pad(other | 0xF0, 0) == (other | 0xF0));
    CHECK(sw_pad(0, 0) == 0);

    CHECK(sw_pad(1u << SW_LEFT, 1)  == 1u << SW_DOWN);
    CHECK(sw_pad(1u << SW_RIGHT, 1) == 1u << SW_UP);
    CHECK(sw_pad(1u << SW_UP, 1)    == 1u << SW_LEFT);
    CHECK(sw_pad(1u << SW_DOWN, 1)  == 1u << SW_RIGHT);
    CHECK(sw_pad(0xFFFF, 1) == 0xFFFF && sw_pad(other, 1) == other);

    /* one panel row against a plain per-pixel reference */
    static uint32_t table[512], out[SW_W * 3 / 4];
    static uint16_t frame[160 * 240];
    srand(1);
    for (int i = 0; i < 512; i++) table[i] = (unsigned)(rand() & 0xFFFFFF) & (i < 256 ? 0x00FF00FFu : 0xFFFFFFu);
    for (int i = 0; i < 160 * 240; i++) frame[i] = (uint16_t)rand();
    for (unsigned py = 0; py < SW_H; py += 7)
    {
        sw_row24(out, (const char *)frame + sw_src_x(py, 0) * 2, 480, table);
        const unsigned char *b = (const unsigned char *)out;
        for (unsigned px = 0; px < SW_W; px++)
        {
            uint16_t v = frame[sw_src_y(px) * 240 + sw_src_x(py, 0)];
            uint32_t want = table[v & 255] | table[256 + (v >> 8)];
            uint32_t got = b[px * 3] | b[px * 3 + 1] << 8 | b[px * 3 + 2] << 16;
            CHECK(got == (want & 0xFFFFFF));
        }
        /* right: the lines from the last to the first */
        sw_row24(out, (const char *)(frame + 159 * 240 + sw_src_x(py, 0)), -480, table);
        for (unsigned px = 0; px < SW_W; px++)
        {
            uint16_t v = frame[(159 - sw_src_y(px)) * 240 + sw_src_x(py, 0)];
            uint32_t want = table[v & 255] | table[256 + (v >> 8)];
            uint32_t got = b[px * 3] | b[px * 3 + 1] << 8 | b[px * 3 + 2] << 16;
            CHECK(got == (want & 0xFFFFFF));
        }
    }
    printf(fails ? "FAILED %d\n" : "ok\n", fails);
    return fails != 0;
}
