/* "Screen: sideways" of gpSP: the 240x160 picture stretched to the whole
 * 240x320 panel, turned a quarter (the player is held turned clockwise).
 * Header only so that ypr0n/test can run the mapping on the PC.
 * Panel pixel (px,py) shows landscape pixel x = 319-py, y = px, so
 * gba_x = (319-py)*240/320 and gba_y = px*160/240 (nearest neighbour).
 * Reused: the idea of the rotated pixel loop of apps/plugins/rockboy/lcd.c
 * and the 565 -> 24 bit table and 8 + 4 byte packing of blit.S. */
#ifndef GPSP_SIDEWAYS_H
#define GPSP_SIDEWAYS_H
#include <stdint.h>
#include <stddef.h>

#define SW_W 240                /* panel width = GBA height scaled by 3/2 */
#define SW_H 320                /* panel height = GBA width scaled by 4/3 */

/* low: only 160 of the 240 source columns, each on two panel rows */
static inline unsigned sw_src_x(unsigned py, int low)
{
    return low ? (319 - py) / 2 * 3 / 2 : (319 - py) * 3 / 4;
}
static inline unsigned sw_src_y(unsigned px) { return px * 2 / 3; }

/* d-pad turned along: physical left = GBA up, right = down, up = right,
 * down = left. Bits are libretro joypad ids (up 4, down 5, left 6, right 7). */
/* "right" (d-pad under the right hand, player turned anticlockwise) is the
 * same turned half: panel row 319-py, the lines from the last to the first. */
#define SW_UP 4
#define SW_DOWN 5
#define SW_LEFT 6
#define SW_RIGHT 7
static inline unsigned sw_pad(unsigned pad, int right)
{
    unsigned keep = pad & ~(0xFu << SW_UP), n = 0;
    if (pad & 1u << SW_LEFT)  n |= 1u << SW_UP;
    if (pad & 1u << SW_RIGHT) n |= 1u << SW_DOWN;
    if (pad & 1u << SW_UP)    n |= 1u << SW_RIGHT;
    if (pad & 1u << SW_DOWN)  n |= 1u << SW_LEFT;
    if (right)      /* the other way round: up <-> down, left <-> right */
        n = (n & (5u << SW_UP)) << 1 | (n & (10u << SW_UP)) >> 1;
    return keep | n;
}

/* One panel row in 24 bit: 160 source lines become 240 pixels, so a source
 * pixel is looked up once (8 in, 12 out = 9 words). Goes to a cached line, that
 * the caller copies to the screen, as often as the row is repeated.
 * table as in rockbox.c: 256 words for the low byte, 256 for the high byte. */
static inline void sw_row24(uint32_t *out, const char *col, ptrdiff_t pitch,
                            const uint32_t *t)
{
    uint32_t s[8];
    for (unsigned n = 0; n < SW_W / 12; n++, out += 9)
    {
        for (unsigned i = 0; i < 8; i++, col += pitch)
        {
            unsigned p = *(const uint16_t *)col;
            s[i] = t[p & 255] | t[256 + (p >> 8)];
        }
#define SW_PACK(o, a, b, c, d) ((o)[0] = (a) | (b) << 24, \
            (o)[1] = (b) >> 8 | (c) << 16, (o)[2] = (c) >> 16 | (d) << 8)
        SW_PACK(out,     s[0], s[0], s[1], s[2]);
        SW_PACK(out + 3, s[2], s[3], s[4], s[4]);
        SW_PACK(out + 6, s[5], s[6], s[6], s[7]);
#undef SW_PACK
    }
}
#endif
