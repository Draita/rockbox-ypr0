#!/usr/bin/env python3
"""Makes the header with the fonts and the background for bootmenu.c.

  mkart.py art.h                                    what is in the source tree
  mkart.py out.h big.fnt small.fnt picture.bmp      a theme's fonts and picture

Fonts: .bdf, or Rockbox .fnt (RB12). The picture is 240x320. Needs Pillow."""
import math, os, struct, sys
from PIL import Image, ImageDraw

W, H = 240, 320
BG = (7, 16, 18)


def load_bdf(path):
    lines = iter(open(path, encoding='latin-1').read().splitlines())
    glyphs = {}
    for l in lines:
        key, *val = l.split() or ['']
        if key == 'FONTBOUNDINGBOX':
            height, base = int(val[1]), int(val[1]) + int(val[3])
        elif key == 'ENCODING':
            code = int(val[0])
        elif key == 'DWIDTH':
            adv = int(val[0])
        elif key == 'BBX':
            w, h, left, bottom = map(int, val)
        elif key == 'BITMAP':
            px = [0] * (adv * height)
            for y in range(h):
                row = next(lines)
                bits = int(row, 16) << 32 >> len(row) * 4
                for x in range(w):
                    X, Y = x + max(left, 0), base - bottom - h + y
                    if bits >> (31 - x) & 1 and X < adv and 0 <= Y < height:
                        px[Y * adv + X] = 15
            glyphs[code] = adv, px
    return height, glyphs


def load_fnt(path):
    d = open(path, 'rb').read()
    assert d[:4] == b'RB12'
    height, _, depth = struct.unpack_from('<3H', d, 6)
    first, _, size, nbits, noffset, nwidth = struct.unpack_from('<6I', d, 12)
    assert depth == 1, 'only fonts with 4-bit alpha'
    fmt, step = ('H', 2) if nbits < 0xFFDB else ('I', 4)
    pos = 36 + nbits
    pos += -pos % step
    offs = struct.unpack_from('<%d%s' % (noffset, fmt), d, pos)
    widths = d[pos + noffset * step:][:nwidth]
    glyphs = {}
    for c in range(32, 127):
        w, o = widths[c - first], 36 + offs[c - first]
        glyphs[c] = w, [15 - (d[o + i // 2] >> i % 2 * 4 & 15) for i in range(w * height)]
    return height, glyphs


def crop(font, texts=None):
    height, glyphs = font
    return height, [glyphs.get(c, glyphs[63]) if not texts or chr(c) in texts
                    else (0, []) for c in range(32, 127)]


def mix(a, b, t):
    return tuple(round(x + (y - x) * t) for x, y in zip(a, b))


def generated():
    """Title bar, a wave pattern and a grid that runs to the horizon."""
    im = Image.new('RGB', (W, H), BG)
    px = im.load()
    for y in range(22):
        for x in range(W):
            px[x, y] = mix((46, 128, 118), (16, 52, 50), y / 21)
    for y in range(5, 18, 2):
        for x in range(76, 169):
            px[x, y] = (76, 160, 149)
    for x in range(W):
        px[x, 0], px[x, 21] = (120, 214, 201), (120, 214, 201)

    bayer = [0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5]
    teal = (72, 178, 164)
    for y in range(22, 97):         # interference of two sources, dithered
        for x in range(134, W):
            v = (math.sin(math.hypot(x - 176, y - 60) / 3.1) +
                 math.sin(math.hypot(x - 226, y - 44) / 3.7)) / 4 + .5
            v *= min(1, (x - 134) / 40)
            if y % 17 == 5:         # a disturbed line
                v = v * .3 + .5 * (x * 7 % 13 > 5)
            if v * 16 > bayer[y % 4 * 4 + x % 4] + 1:
                px[x, y] = mix(BG, teal, .35 + .6 * v)
    dr = ImageDraw.Draw(im)
    dim = mix(BG, teal, .2)
    for i in range(-16, 17):
        dr.line((120 + i * 6, 150, 120 + i * 44, 320), dim)
    y, step = 150, 3
    while y < H:
        dr.line((0, int(y), W, int(y)), dim)
        y, step = y + step, step * 1.32
    return im


def theme(path):
    im = Image.open(path).convert('RGB')
    assert im.size == (W, H)
    # make room for the title: over the clock, and move the face to the right
    face = im.crop((127, 22, W - 12, 98))
    ImageDraw.Draw(im).rectangle((0, 22, 138, 97), BG)
    im.paste(face, (139, 22))
    px = im.load()
    for y in range(98, H):          # text goes over it
        for x in range(W):
            px[x, y] = mix(BG, px[x, y], .4)
    return im


def frame(im):
    dr = ImageDraw.Draw(im)
    px = im.load()
    for y in range(265, 316):       # panel for the controls
        for x in range(6, 234):
            px[x, y] = mix((14, 34, 34), (9, 20, 22), (y - 265) / 50)
    for y in range(23, H, 2):       # scanlines
        for x in range(W):
            px[x, y] = mix(px[x, y], (0, 0, 0), .28)
    for box in ((3, 95, 236, 261), (6, 265, 233, 315)):
        dr.rectangle(box, outline=(38, 92, 86))
        x0, y0, x1, y1 = box
        for x, sx in ((x0, 1), (x1, -1)):
            for y, sy in ((y0, 1), (y1, -1)):
                dr.line((x, y, x + 7 * sx, y), (150, 240, 226))
                dr.line((x, y, x, y + 7 * sy), (150, 240, 226))
    dr.line((8, 78, 122, 78), (38, 92, 86))
    dr.line((8, 78, 36, 78), (150, 240, 226))
    return im


def numbers(vals):
    out, line = [], ''
    for v in vals:
        if len(line) > 74:
            out.append(line)
            line = ''
        line += '%d,' % v
    return '\n'.join(out + [line])


def main(out, big=None, small=None, picture=None):
    fonts = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../fonts/')
    load = lambda p: load_bdf(p) if p.endswith('.bdf') else load_fnt(p)
    big = crop(load(big or fonts + '18-Adobe-Helvetica-Bold.bdf'), 'COPLAND OS')
    small = crop(load(small or fonts + '14-Adobe-Helvetica-Bold.bdf'))
    im = frame(theme(picture) if picture else generated())
    im = im.quantize(256, Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    pal, data = im.getpalette(), im.tobytes()
    order = sorted(set(data), key=lambda i: -data.count(i))   # small numbers
    index = {v: i for i, v in enumerate(order)}

    with open(out, 'w', newline='\n') as f:
        f.write('/* Made by mkart.py, don\'t edit */\n'
                'struct font { int height; const unsigned char *width; '
                'const unsigned short *offset;\n'
                '              const unsigned char *alpha; };\n')
        for name, (height, glyphs) in (('big', big), ('small', small)):
            offs = [0]
            for w, px in glyphs:
                assert len(px) == w * height
                offs.append(offs[-1] + len(px))
            assert offs[-1] < 65536
            for typ, arr, vals in (
                    ('char', 'width', [g[0] for g in glyphs]),
                    ('short', 'offset', offs[:-1]),
                    ('char', 'alpha', [p for g in glyphs for p in g[1]])):
                f.write('static const unsigned %s %s_%s[] = {\n%s\n};\n'
                        % (typ, name, arr, numbers(vals)))
            f.write('static const struct font font_%s = { %d, %s_width, '
                    '%s_offset, %s_alpha };\n' % (name, height, name, name, name))
        f.write('/* blue, green, red */\n'
                'static const unsigned char bg_palette[256][3] = {\n%s\n};\n' %
                '\n'.join('{%d,%d,%d},' % tuple(pal[i * 3:i * 3 + 3][::-1])
                          for i in order))
        f.write('static const unsigned char bg_pixels[%d] = {\n%s\n};\n'
                % (W * H, numbers(index[v] for v in data)))


if __name__ == '__main__':
    main(*sys.argv[1:])
