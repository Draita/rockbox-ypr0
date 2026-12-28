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

static inline unsigned sw_src_x(unsigned py) { return (319 - py) * 3 / 4; }
static inline unsigned sw_src_y(unsigned px) { return px * 2 / 3; }

/* d-pad turned along: physical left = GBA up, right = down, up = right,
 * down = left. Bits are libretro joypad ids (up 4, down 5, left 6, right 7). */
#define SW_UP 4
#define SW_DOWN 5
#define SW_LEFT 6
#define SW_RIGHT 7
static inline unsigned sw_pad(unsigned pad)
{
    unsigned keep = pad & ~(0xFu << SW_UP), n = 0;
    if (pad & 1u << SW_LEFT)  n |= 1u << SW_UP;
    if (pad & 1u << SW_RIGHT) n |= 1u << SW_DOWN;
    if (pad & 1u << SW_UP)    n |= 1u << SW_RIGHT;
    if (pad & 1u << SW_DOWN)  n |= 1u << SW_LEFT;
    return keep | n;
}

/* byte offset of the source line for each panel column; pitch in bytes */
static inline void sw_line_offsets(uint32_t *off, size_t pitch)
{
    for (unsigned px = 0; px < SW_W; px++)
        off[px] = sw_src_y(px) * pitch;
}

/* One panel row in 24 bit, straight to the scanout. table as in rockbox.c
 * (256 words for the low byte of a pixel, 256 for the high byte). Four pixels
 * are three words; the stores run in order (the screen memory is not cached). */
static inline void sw_row24(uint32_t *out, const char *col, const uint32_t *off,
                            const uint32_t *t)
{
#define SW_PX(i) (t[*(const uint16_t *)(col + off[i]) & 255] | \
                  t[256 + (*(const uint16_t *)(col + off[i]) >> 8)])
    for (unsigned px = 0; px < SW_W; px += 4)
    {
        uint32_t a = SW_PX(px), b = SW_PX(px + 1), c = SW_PX(px + 2), d = SW_PX(px + 3);
        out[0] = a | b << 24;
        out[1] = b >> 8 | c << 16;
        out[2] = c >> 16 | d << 8;
        out += 3;
    }
#undef SW_PX
}
#endif
