# boxid.py <rockbox.r0n> <rockbox.elf.nm>: the id that the black box gives a
# build, image_id() in boxbank-ypr0n.c. GPL v2 or later.
import struct
import sys

sym = {}
for line in open(sys.argv[2]):
    part = line.split()
    if len(part) == 3:
        sym[part[2]] = int(part[0], 16)
size = sym['_rodataend'] - sym['_loadaddress']
image = open(sys.argv[1], 'rb').read()[:size]
total = 5381
for word, in struct.iter_unpack('<I', image[:size & ~3]):
    total = (total * 33 + word) & 0xffffffff
print('id %08x' % total)
