#!/usr/bin/env python3
"""check-release.py <stage dir>: fails (exit 1) if the folder holds anything that must not be released."""
import os, re, sys
root = sys.argv[1]; bad = []
FORBID_NAME = re.compile(r'(mboot|lightrom_|rootfs|sysdata|zimage|\bbios|\.(wad|gba|gbc|gb|nds|iso|rom|img|tcd|pdf|mp3|flac|ogg|oga|opus|m4a|aac|wma|ape|mpc|wv|alac|aiff|wav|sid|spc|nsf|vgm|midi?|mod|zip|7z|tar|gz|jpe?g|png|gif|map|sqlite|db|ignore)$)', re.I)
# the only exceptions to FORBID_NAME
ALLOW_NAME = re.compile(r'^(make-rom\.py|sdcard/\.rocknative/rocks/.*\.rock|sdcard/\.rocknative/rocks/viewers/(gif|png|jpeg|bmp|ppm)\.ovl|sdcard/\.rocknative/langs/voicestrings\.zip|sdcard/\.rocknative/(bookmark|talkclips)\.ignore)$')
BMP_OK = re.compile(r'^sdcard/\.rocknative/(backdrops/cabbiev2\.bmp|wps/cabbiev2/[^/]+\.bmp|icons/(tango_icons[^/]*|viewers\.6x8x16)\.bmp|rocks/demos/pictureflow_[a-z]+\.bmp)$')
TEXT_BAD = [(re.compile(rb'[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}'), 'e-mail address'),
            (re.compile(rb'[A-Za-z]:[\\/]+Users[\\/]', re.I), 'C:/Users path'),
            (re.compile(rb'/(home|Users)/[a-z0-9_]+/', re.I), 'home path'),
            (re.compile(rb'(MBoot|Linux|RootFS|Sysdata) : size\(\d'), 'R0.ROM header'),
            (re.compile(rb'Dir : /'), 'R0.ROM header')]
# upstream licence texts of Rockbox and its fonts name authors with addresses; only these may (a licence question, see LICENSES.md)
EMAIL_OK = re.compile(r'^sdcard/\.rocknative/(docs/(LICENSES|profontdoc)\.txt|fonts/COPYING-fonts\.txt)$')
n = 0
for d, _, fs in os.walk(root):
    for f in fs:
        p = os.path.join(d, f); r = os.path.relpath(p, root).replace('\\', '/'); n += 1
        if FORBID_NAME.search(r) and not ALLOW_NAME.match(r):
            if not (BMP_OK.match(r) or r in ('guard/guard-c.bin', 'guard/text.bin', 'menu/menu.bin')):
                bad.append('%s: forbidden file type or name' % r)
        data = open(p, 'rb').read()
        if len(data) > 0x28 and data[0x24:0x28] == b'\x18\x28\x6f\x01' and r != 'sdcard/.rocknative/rockbox.r0n':
            bad.append('%s: looks like a Linux zImage' % r)
        if b'LightROM for Rockbox Port' in data:
            bad.append('%s: holds the LightROM header' % r)
        if r.startswith('sdcard/') and re.search(r'(wad|doom\.rock)$', r, re.I) and not r.endswith('doom.rock'):
            bad.append('%s: WAD' % r)
        for rx, why in TEXT_BAD:
            if why == 'e-mail address' and (EMAIL_OK.match(r) or b'\0' in data[:4096]):
                continue    # binary files (fonts, codecs) give false hits
            m = rx.search(data)
            if m:
                bad.append('%s: %s (%r)' % (r, why, m.group(0)[:60]))
for r in ('make-rom.py', 'INSTALL.md', 'RELEASE-NOTES.md', 'LICENSES.md', 'COPYING', 'guard/guard-c.bin', 'menu/menu.bin',
          'sdcard/.rocknative/rockbox.r0n', 'sdcard/.rocknative/rocks/viewers/gpsp.rock'):  # gpsp is skipped without g++
    if not os.path.isfile(os.path.join(root, r)): bad.append('%s: missing' % r)
# every top-level entry must be listed in LICENSES.md
lic = open(os.path.join(root, 'LICENSES.md'), encoding='utf8').read()
for t in sorted(os.listdir(root)):
    if t != 'SHA256SUMS' and '`%s' % t not in lic: bad.append('%s: top-level entry without a licence line' % t)
print('checked %d files' % n)
for b in bad[:60]: print('FAIL', b)
if len(bad) > 60: print('... and %d more' % (len(bad) - 60))
sys.exit(1 if bad else 0)
