#!/usr/bin/env python3
"""Builds and checks the image that MBoot starts in place of Linux.

  mkguard.py text <font.bdf> <text.bin> <line> [<line>..]
  mkguard.py branches <guard.bin>       after build.sh, needs the .nm beside it
  mkguard.py pack <guard.bin> <linux.zImage> <image> [<second.bin>]
  mkguard.py check <image>

pack and check accept one guard only: the audited one, by its SHA-256.
Never makes an R0.ROM. GPL v2 or later."""
import hashlib, os, re, struct, sys, zlib

H = {}
for name, value in re.findall(r'^#define\s+(\w+)\s+(0x[0-9a-fA-F]+|\d+)\b',
        open(os.path.join(os.path.dirname(os.path.abspath(__file__)),
                          'guard.h')).read(), re.M):
    H[name] = int(value, 0)
LINUX_MD5 = '4f61c61e43765ac2e773b0a19e3cd3e0'
# The audited guard, variant C, and the numbers it was built with. A new guard
# needs a new audit before these change.
GUARD_SIZE = 776
GUARD_SHA256 = \
    '0cc4438441ee40df69c643e0560abf94dd35abfc38f083c0f5cff8edc5b410ea'
LAYOUT = {'IMAGE_ADDR': 0x40008000, 'IMAGE_MAX': 0x400000,
          'HEADER_OFFSET': 0x100, 'LINUX_OFFSET': 0x1000,
          'LINUX_SIZE': 1115820, 'GUARD_OFFSET': 0x112000,
          'SECOND_OFFSET': 0x113000, 'SECOND_ADDR': 0x41000000,
          'HEADER_MAGIC': 0x54473052, 'HEADER_VERSION': 1,
          'PART_LINUX': 1, 'PART_SECOND': 2}
ROWS = 48                           # TEXT_ROWS


def need(ok, why):
    """Not assert: python -O leaves those out."""
    if not ok:
        raise SystemExit('mkguard: refused: %s' % (why,))


def text(font, out, *lines):
    glyphs, height, up = {}, 0, 0
    for g in open(font, encoding='latin-1').read().split('STARTCHAR')[1:]:
        code = int(re.search(r'ENCODING (-?\d+)', g)[1])
        bbx = [int(v) for v in re.search(r'BBX (.*)', g)[1].split()]
        rows = re.search(r'BITMAP\n(.*?)ENDCHAR', g, re.S)[1].split()
        glyphs[code] = (int(re.search(r'DWIDTH (\d+)', g)[1]), bbx, rows)
    step = ROWS // len(lines)
    bits = [[0] * 240 for _ in range(ROWS)]
    for n, line in enumerate(lines):
        x = (240 - sum(glyphs[ord(c)][0] for c in line)) // 2
        need(x >= 0, 'too wide: ' + line)
        base = n * step + step * 3 // 4
        for c in line:
            width, (w, h, left, below), rows = glyphs[ord(c)]
            for r, row in enumerate(rows):
                for i in range(w):
                    if int(row, 16) >> (len(row) * 4 - 1 - i) & 1:
                        bits[base - below - h + r][x + left + i] = 1
            x += width
    open(out, 'wb').write(b''.join(
        int(''.join(map(str, r)), 2).to_bytes(30, 'big') for r in bits))


def branches(name):
    """Every branch must stay inside the guard's code. Works on guard-x.bin."""
    code = open(name, 'rb').read()
    sym = {n: int(a, 16) for a, _, n in
           (l.rsplit(None, 2) for l in open(name[:-4] + '.nm')
            if l[0] != ' ')}
    base = H['IMAGE_ADDR'] + H['GUARD_OFFSET']
    need(sym.get('guard') == base and sym.get('start_linux', 0) > base,
         'guard is not at its address')
    need(not [n for n in sym if 'veneer' in n or 'ABS' in n], 'veneer')
    data = [(sym['saved'], sym['saved_end'])]
    for a, b in (('window', 'text_end'), ('crc_table', 'crc_end')):
        if a in sym:
            data.append((sym[a], sym[b]))
    literals = set()                # addresses that ldr rX, [pc, #n] reads
    words = [(base + i, struct.unpack_from('<I', code, i)[0])
             for i in range(0, len(code) - 3, 4)]
    words = [(a, w) for a, w in words
             if not any(x <= a < y for x, y in data)]
    for a, w in words:
        if w & 0x0f7f0000 == 0x051f0000 and a not in literals:
            literals.add(a + 8 + (w & 0xfff) * (1 if w >> 23 & 1 else -1))
    inside = {a for a, _ in words} - literals
    count, jumps = 0, []
    for a, w in words:
        if a in literals:
            continue
        if w & 0x0e000000 == 0x0a000000:
            to = a + 8 + ((w & 0xffffff ^ 0x800000) - 0x800000) * 4
            need(to in inside, 'branch at %x to %x' % (a, to))
            count += 1
        elif w & 0x0ffffff0 == 0x012fff10:
            need(w & 15 in (11, 14), 'bx at %x' % a)    # back to the caller
        elif w & 0x0c00f000 == 0x0400f000 or w & 0x0c00f000 == 0xf000 \
                and w & 0x0f900000 not in (0x01100000, 0x03100000):
            jumps.append('%x: %08x' % (a, w))   # writes the pc otherwise
    print('%s: %d branches, all inside; other jumps %s'
          % (os.path.basename(name), count, jumps))
    # to Linux, and in the guard to the second part
    need(len(jumps) == (2 if 'crc_table' in sym else 1), jumps)


def build(guard, linux, second=b''):
    """The image, unchecked: tests also use it for variants A and B."""
    second += bytes(-len(second) % 4)
    image = bytearray(H['SECOND_OFFSET']) + second

    def put(offset, data, end):
        need(offset + len(data) <= end, 'part too large')
        image[offset:offset + len(data)] = data
    # the first instruction: b guard (the CPU is 8 bytes ahead)
    put(0, struct.pack('<I', 0xea000000 | (H['GUARD_OFFSET'] - 8) >> 2), 4)
    put(H['HEADER_OFFSET'], struct.pack('<14I',
        H['HEADER_MAGIC'], H['HEADER_VERSION'], 2 if second else 1, 0,
        H['PART_LINUX'], H['LINUX_OFFSET'], len(linux), H['IMAGE_ADDR'],
        zlib.crc32(linux),
        *((H['PART_SECOND'], H['SECOND_OFFSET'], len(second), H['SECOND_ADDR'],
           zlib.crc32(second)) if second else (0,) * 5)), H['LINUX_OFFSET'])
    put(H['LINUX_OFFSET'], linux, H['GUARD_OFFSET'])
    put(H['GUARD_OFFSET'], guard, H['SECOND_OFFSET'])
    return bytes(image)


def check_guard(d):
    need(len(d) == GUARD_SIZE and hashlib.sha256(d).hexdigest() ==
         GUARD_SHA256, 'this is not the audited guard')


def pack(guard, linux, out, second=None):
    guard, linux = open(guard, 'rb').read(), open(linux, 'rb').read()
    check_guard(guard)
    second = open(second, 'rb').read() if second else b''
    image = build(guard, linux, second)
    check_image(image)
    open(out, 'wb').write(image)


def check_image(d):
    for name, value in LAYOUT.items():
        need(H.get(name) == value, 'guard.h has another ' + name)
    need(len(d) >= H['SECOND_OFFSET'], 'cut off')
    need(len(d) <= H['IMAGE_MAX'], 'larger than what MBoot reads')
    first, = struct.unpack_from('<I', d)
    need(first == 0xea000000 | (H['GUARD_OFFSET'] - 8) >> 2, 'first word')
    linux = d[H['LINUX_OFFSET']:H['LINUX_OFFSET'] + H['LINUX_SIZE']]
    need(hashlib.md5(linux).hexdigest() == LINUX_MD5, "not LightROM's kernel")
    check_guard(d[H['GUARD_OFFSET']:H['GUARD_OFFSET'] + GUARD_SIZE])
    # Everything else must be what build() makes of the parts: each header
    # field, each unused byte and the end of the file
    second = d[H['SECOND_OFFSET']:]
    need(len(second) % 4 == 0, 'second part is not whole words')
    want = build(d[H['GUARD_OFFSET']:H['GUARD_OFFSET'] + GUARD_SIZE], linux,
                 second)
    if d != want:
        at = next(i for i, (a, b) in enumerate(zip(d, want)) if a != b)
        need(False, 'wrong byte at 0x%x%s' % (at, ' (header)' if
             0 <= at - H['HEADER_OFFSET'] < 56 else ''))
    print('LightROM and the audited guard, second part: %d bytes, CRC %08x'
          % (len(second), zlib.crc32(second)))
    print('image: %d bytes, %d free, MD5 %s' % (len(d), H['IMAGE_MAX'] - len(d),
          hashlib.md5(d).hexdigest()))


if __name__ == '__main__':
    if sys.argv[1:2] == ['check'] and len(sys.argv) == 3:
        check_image(open(sys.argv[2], 'rb').read())
    elif sys.argv[1:2] in (['text'], ['branches'], ['pack']):
        globals()[sys.argv[1]](*sys.argv[2:])
    else:
        sys.exit(__doc__)
