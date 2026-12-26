"""Is the internal flash's controller out of reach?

usage: flash-closed.py TABLES.bin L1_ADDRESS
TABLES.bin: memory of a running image (player or emulator) from L1_ADDRESS on,
32 kB: 0x43fe8000 for Rockbox and the test program, 0x41704000 for the menu.
Looks at every address, so also finds a copy at another place. Domain 1 does not
count: only a build with YPR0N_FLASH_READ has it, switched off in the processor
except during a read."""
import struct
import sys

MB = 0x100000
data, base = open(sys.argv[1], "rb").read(), int(sys.argv[2], 0)
CLOSED = [(0x7FFF0000, 0x80000000), (0xE3FDB000, 0xE3FDC000)]


def word(addr):
    return struct.unpack_from("<I", data, addr - base)[0]


def pages():
    """(virtual, real, size, domain, domain in use) of all that is mapped"""
    for i in range(4096):
        e = word(base + 4 * i)
        if e & 3 == 2:
            yield i * MB, e & -MB, MB, e >> 5 & 15
        elif e & 3 == 1:
            for p in range(256):
                s = word((e & ~0x3FF) + 4 * p)
                if s & 3:
                    assert s & 2, "large page"
                    yield i * MB + p * 0x1000, s & ~0xFFF, 0x1000, e >> 5 & 15


count, wrong = 0, []
for va, pa, size, domain in pages():
    count += 1
    if domain != 1 and any(pa < b and pa + size > a for a, b in CLOSED):
        wrong.append("%08x -> %08x" % (va, pa))
assert count > 50, "these are no page tables"
if wrong:
    sys.exit("BAD, open: " + ", ".join(wrong))
print("ok: %d entries, none leads to the flash controller" % count)
