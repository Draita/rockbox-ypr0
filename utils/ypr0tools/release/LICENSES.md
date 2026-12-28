# Top-level files and their licences

Everything made by this project is GPL v2 or later. Files from Rockbox keep the licence of Rockbox.
No file from Samsung or LightROM is in this package.

| Top-level file | What | Licence |
|---|---|---|
| `INSTALL.md` | install notes | GPL v2 or later |
| `RELEASE-NOTES.md` | release notes | GPL v2 or later |
| `LICENSES.md` | this list | GPL v2 or later |
| `COPYING` | text of the GNU GPL, version 2 | GPL v2 (licence text) |
| `make-rom.py` | builds `R0.ROM` and `R0-original.ROM` from your own LightROM file. Contains the 128-byte key from `utils/ypr0tools/common.c` of the Rockbox source (Copyright 2013 Lorenzo Miori) | GPL v2 or later |
| `guard/` | the guard: binary `guard-c.bin`, source `guard.S`, `guard.h`, `build.sh`, `text.bin`, `mkguard.py` | GPL v2 or later |
| `menu/` | `menu.bin`, the start menu (Rockbox code and project code) | GPL v2 or later |
| `sdcard/` | the folder `.rocknative` for the root of the SD card: `rockbox.r0n`, codecs, plugins, fonts, language files, icons, stock themes (cabbiev2, classic_statusbar, failsafe), docs | Rockbox: GPL v2 or later. Some parts have their own licences, see below |
| `SHA256SUMS` | hashes of all files in the zip | not copyrightable |

## Parts inside `sdcard/.rocknative` with their own licence

Details are in `.rocknative/docs/LICENSES.txt` and `.rocknative/fonts/COPYING-fonts.txt`.

- Fonts: many different free licences (for example GNU Unifont, Terminus, ProFont, Fusion Pixel, WenQuanYi, Galmuri).
- Plugins: Rockbox's own plugins are GPL v2 or later. Some are ports with their own terms
  (for example Lua, sgt-puzzles, gpSP, ZXBox, PacBox, ChessBox, Doom).
- Language files, codepages, codecs: Rockbox, GPL v2 or later (some codecs from libraries with other free licences).

Apart from gpSP (GPL v2), the plugins and fonts are the ones Rockbox itself ships. Their source is on the branch named
in `INSTALL.md`. xrick is left out because it has the original game data built in. This was not checked by a lawyer.
