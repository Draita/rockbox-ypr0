#!/usr/bin/env python3
"""guardcmp.py BEFORE.img AFTER.img: two copies of a card, one from before the debug
build ran. Only /.rocknative/debug, debug-rockbox and what was free may differ. Prints
what test-guard.c should find. GPL v2 or later."""
import struct
import sys

OURS = ('/.rocknative/debug/', '/.rocknative/debug-rockbox/')


class Card:
    def __init__(self, name):
        self.d = open(name, 'rb').read()
        self.start, = struct.unpack_from('<I', self.d, 454)
        b = self.d[self.start * 512:][:512]
        self.size = b[13] * 512
        reserved, = struct.unpack_from('<H', b, 14)
        fat, self.root = (struct.unpack_from('<I', b, i)[0] for i in (36, 44))
        self.info = (self.start + struct.unpack_from('<H', b, 48)[0]) * 512
        self.fat1 = (self.start + reserved) * 512
        self.fat2 = self.fat1 + fat * 512
        self.data = self.fat2 + fat * 512
        total, = struct.unpack_from('<I', b, 32)
        self.count = (total - reserved - 2 * fat) * 512 // self.size
        self.fat = struct.unpack_from(f'<{self.count + 2}I', self.d, self.fat1)
        self.owner = {}
        self.walk(self.root, '/')

    def cluster(self, c):
        at = self.data + (c - 2) * self.size
        return self.d[at:at + self.size]

    def chain(self, c, path):
        while 2 <= c < 0xffffff7:
            assert c not in self.owner, f'cluster {c} twice'
            self.owner[c] = path
            yield c
            c = self.fat[c] & 0xfffffff

    def walk(self, first, path):
        d = b''.join(self.cluster(c) for c in list(self.chain(first, path)))
        long = ''
        for i in range(0, len(d), 32):
            e = d[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xe5:
                long = ''
            elif e[11] & 0x3f == 15:
                part = (e[1:11] + e[14:26] + e[28:]).decode('utf-16le', 'replace')
                long = part.split('\0')[0].rstrip('\uffff') + long
            else:
                name = long or (e[:8].decode('latin1').rstrip() + '.' +
                                e[8:11].decode('latin1')).rstrip(' .')
                long = ''
                c = (struct.unpack_from('<H', e, 20)[0] << 16 |
                     struct.unpack_from('<H', e, 26)[0])
                if e[11] & 8 or e[0] == 0x2e or not c:
                    continue
                if e[11] & 16:
                    self.walk(c, path + name + '/')
                else:
                    list(self.chain(c, path + name))


def ours(path):
    return path.startswith(OURS)


a, b = Card(sys.argv[1]), Card(sys.argv[2])
bad = []
theirs = [c for c, path in a.owner.items() if not ours(path)]
for c in theirs:
    if a.cluster(c) != b.cluster(c):
        bad.append(f'{a.owner[c]}: cluster {c} changed')
    if a.fat[c] != b.fat[c]:
        bad.append(f'{a.owner[c]}: FAT of {c} changed')
bad += [f'{path}: new' for c, path in b.owner.items()
        if not ours(path) and c not in a.owner]
before = bytearray(a.d[:a.data])
after = bytearray(b.d[:b.data])
for x in before, after:
    x[a.info + 488:a.info + 496] = bytes(8)
if before[:a.fat1] != after[:a.fat1]:
    bad.append('something before the FAT changed')
if b.d[b.fat1:b.fat2] != b.d[b.fat2:b.data]:
    bad.append('the two FATs differ')
used = sorted(c for c, path in b.owner.items() if ours(path))
total = 0
for c in used:
    total = (total * 31 + c) & 0xffffffff
print(f'{len(theirs)} clusters of others, {len(bad)} changes there', *bad[:20], sep='\n')
print(f'ours now: {len(used)} clusters, sum {total:x}')
print('lost clusters:', sum(1 for c in range(2, b.count + 2)
                            if b.fat[c] & 0xfffffff and c not in b.owner))
sys.exit(bool(bad))
