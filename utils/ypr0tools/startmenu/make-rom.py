#!/usr/bin/env python3
"""make-rom.py: builds the two files for the "start menu" experiment on the
Samsung YP-R0 from YOUR OWN LightROM 4.6 R0.ROM. EXPERIMENTAL.

  python3 make-rom.py  <your LightROM 4.6 R0.ROM>  [-o <folder>] [--guard F] [--menu F]

Output (in <folder>, default "output" next to this script):
  R0.ROM           the update to copy to the player: guard + LightROM's Linux + start menu
  R0-original.ROM  the way back: LightROM's own Linux again

Only the Linux part changes. MBoot, RootFS and Sysdata stay empty in both
files, so the bootloader is never written. This script never writes to a
drive by itself and never touches the input file. Python 3 standard library
only. Nothing of Samsung's or LightROM's is shipped with this program: it
needs your file.

The obfuscation key is g_yp_key from utils/ypr0tools/common.c in the Rockbox
source (Copyright (C) 2013 Lorenzo Miori, GPL v2 or later).
GPL v2 or later. NO WARRANTY."""
import argparse, hashlib, os, re, struct, sys, zlib

LINUX_MD5 = '4f61c61e43765ac2e773b0a19e3cd3e0'      # LightROM 4.6 Final X
GUARD_SIZE = 776
GUARD_SHA256 = '0cc4438441ee40df69c643e0560abf94dd35abfc38f083c0f5cff8edc5b410ea'
KEY = bytes.fromhex(
    'a304b9cd34134a191931dfbb8f3d7f09423c963341a995f1d0ac1637573528e7'
    '0bc212093942d296f500d2233724e28e503c6e23eb68ed31b7eec0c709f8399d'
    '51ed17956409e0f9f0ef86c00446898a6e2769dec7311eee3c3f170544bbbb1d'
    '3d5d6ef27815d63ccc7d671ab8d2795497a25858f74e5e504269dce73a872e22')
NAMES = [b'MBoot', b'Linux', b'RootFS', b'Sysdata']
# The image layout (guard.h)
IMAGE_ADDR, IMAGE_MAX = 0x40008000, 0x400000
HEADER_OFFSET, LINUX_OFFSET, LINUX_SIZE = 0x100, 0x1000, 1115820
GUARD_OFFSET, SECOND_OFFSET, SECOND_ADDR = 0x112000, 0x113000, 0x41000000
HEADER_MAGIC, HEADER_VERSION, PART_LINUX, PART_SECOND = 0x54473052, 1, 1, 2
MAX_ROM = 64 * 1024 * 1024


class Refused(Exception):
    pass


def need(ok, why):
    """Not assert: python -O would remove those."""
    if not ok:
        raise Refused(why)


def md5(b):
    return hashlib.md5(b).hexdigest()


def xor(b):
    n = len(b)
    k = (KEY * (n // 128 + 1))[:n]
    return (int.from_bytes(b, 'little') ^ int.from_bytes(k, 'little')).to_bytes(n, 'little')


def read_rom(d):
    """Decode an R0.ROM. Every checksum must match (MBoot with its table
    zeroed, as MBoot itself checks it). Returns (parts, first 5 header lines)."""
    need(len(d) > 200, 'file is too small to be an R0.ROM')
    lines = d[:1000].split(b'\n')[:9]
    need(len(lines) == 9, 'no R0.ROM header found')
    m = [re.fullmatch(rb'(\w+) : size\((\d+)\),checksum\((\w{32})\)\r?', l)
         for l in lines[5:9]]
    need(all(m), 'header is not that of a LightROM R0.ROM')
    need([x[1] for x in m] == NAMES, 'parts in the header are not MBoot, Linux, RootFS, Sysdata')
    off = sum(len(l) + 1 for l in lines)
    parts = []
    for x in m:
        n = int(x[2])
        need(n < MAX_ROM, 'part %s has a silly size' % x[1].decode())
        if n:
            off = (off + 3) & ~3
        need(off + n <= len(d), 'file is cut off (part %s runs past the end)' % x[1].decode())
        b = xor(d[off:off + n])
        off += n
        c = b[:0x40] + bytes(0x400) + b[0x440:] if x[1] == b'MBoot' and n else b
        need(md5(c) == x[3].decode(), 'checksum of part %s is wrong: file is damaged or not LightROM 4.6'
             % x[1].decode())
        parts.append(b)
    need(off == len(d), 'file has %d bytes too many at the end' % (len(d) - off))
    return parts, lines[:5]


def write_rom(linux, head):
    """An R0.ROM with only a Linux part."""
    parts = [b'', linux, b'', b'']
    h = b''.join(l + b'\n' for l in head) + b''.join(
        b'%s : size(%d),checksum(%s)\n' % (n, len(b), md5(b).encode())
        for n, b in zip(NAMES, parts))
    return h + bytes(-len(h) % 4) + xor(linux)


def build_image(guard, linux, second):
    """What MBoot loads to IMAGE_ADDR: first word jumps to the guard, header,
    LightROM's Linux unchanged, guard, menu."""
    second += bytes(-len(second) % 4)
    image = bytearray(SECOND_OFFSET) + second

    def put(off, data, end):
        need(off + len(data) <= end, 'part too large')
        image[off:off + len(data)] = data
    put(0, struct.pack('<I', 0xea000000 | (GUARD_OFFSET - 8) >> 2), 4)
    put(HEADER_OFFSET, struct.pack(
        '<14I', HEADER_MAGIC, HEADER_VERSION, 2 if second else 1, 0,
        PART_LINUX, LINUX_OFFSET, len(linux), IMAGE_ADDR, zlib.crc32(linux),
        *((PART_SECOND, SECOND_OFFSET, len(second), SECOND_ADDR, zlib.crc32(second))
          if second else (0,) * 5)), LINUX_OFFSET)
    put(LINUX_OFFSET, linux, GUARD_OFFSET)
    put(GUARD_OFFSET, guard, SECOND_OFFSET)
    return bytes(image)


def check_image(d, guard, second):
    need(SECOND_OFFSET <= len(d) <= IMAGE_MAX, 'image has a wrong size')
    need(d[LINUX_OFFSET:LINUX_OFFSET + LINUX_SIZE] and
         md5(d[LINUX_OFFSET:LINUX_OFFSET + LINUX_SIZE]) == LINUX_MD5, "image does not hold LightROM's kernel")
    need(d[GUARD_OFFSET:GUARD_OFFSET + GUARD_SIZE] == guard, 'guard is not in the image')
    need(d[SECOND_OFFSET:SECOND_OFFSET + len(second)] == second, 'menu is not in the image')
    need(d == build_image(guard, d[LINUX_OFFSET:LINUX_OFFSET + LINUX_SIZE], second),
         'image is not what it should be, byte for byte')


def main():
    ap = argparse.ArgumentParser(description='Build R0.ROM and R0-original.ROM (EXPERIMENTAL).')
    ap.add_argument('rom', help='your own LightROM 4.6 R0.ROM')
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument('-o', '--out', default=os.path.join(here, 'output'), help='output folder')
    ap.add_argument('--guard', default=os.path.join(here, 'guard', 'guard-c.bin'))
    ap.add_argument('--menu', default=os.path.join(here, 'menu', 'menu.bin'))
    a = ap.parse_args()
    try:
        for f in (a.rom, a.guard, a.menu):
            need(os.path.isfile(f), 'no such file: %s' % f)
        d = open(a.rom, 'rb').read()
        parts, head = read_rom(d)
        print('input: every checksum is right (%d bytes)' % len(d))
        old = parts[1]
        need(md5(old) == LINUX_MD5 and len(old) == LINUX_SIZE,
             'the Linux part is not the known one (LightROM 4.6 Final X, MD5 %s). Refused.' % LINUX_MD5)
        need(all(len(p) for p in parts), 'input is not a full R0.ROM (a part is empty). Use the one from LightROM 4.6.')
        guard = open(a.guard, 'rb').read()
        need(len(guard) == GUARD_SIZE and hashlib.sha256(guard).hexdigest() == GUARD_SHA256,
             'this is not the audited guard')
        menu = open(a.menu, 'rb').read()
        need(0 < len(menu) <= IMAGE_MAX - SECOND_OFFSET, 'menu has a wrong size')
        print('guard sha256 %s\nmenu  sha256 %s (%d bytes)' % (GUARD_SHA256, hashlib.sha256(menu).hexdigest(), len(menu)))
        image = build_image(guard, old, menu)
        check_image(image, guard, menu + bytes(-len(menu) % 4))
        outs = [('R0.ROM', write_rom(image, head)), ('R0-original.ROM', write_rom(old, head))]
        # decode both again and compare
        for (name, rom), want in zip(outs, (image, old)):
            p, h = read_rom(rom)
            need(p == [b'', want, b'', b''] and h == head, 'decoding %s again gave something else' % name)
        os.makedirs(a.out, exist_ok=True)
        for name, rom in outs:
            need(os.path.abspath(os.path.join(a.out, name)) != os.path.abspath(a.rom),
                 'output would overwrite the input')
        for name, rom in outs:
            path = os.path.join(a.out, name)
            with open(path, 'wb') as f:
                f.write(rom)
            need(open(path, 'rb').read() == rom, 'written file differs from what was made: %s' % path)
            print('%-16s %8d bytes  sha256 %s' % (name, len(rom), hashlib.sha256(rom).hexdigest()))
        print('Done. Only the Linux part differs from LightROM; MBoot, RootFS, Sysdata are empty.\n'
              'Nothing was written to any drive. Copy R0.ROM to the player yourself, as INSTALL.md says.')
    except Refused as e:
        sys.exit('make-rom: refused: %s' % e)


if __name__ == '__main__':
    main()
