# Release notes: Rockbox for the YP-R0 without Linux, start menu (EXPERIMENTAL)

**This is experimental.** It was tested on **one single player**. You use it at your own risk.
A failed flash can leave a player that needs recovery. **Nobody here has tested such a recovery.**
Read `INSTALL.md` before you do anything.

## New in 0.2

- Deep sleep: hold Power to sleep, press it to wake up. Off at first (setting "Sleep instead of power off").
- Lower battery use: the processor pauses when idle, and its speed and voltage go down.
- USB: as a drive, or as a sound card for a PC (setting "USB-DAC").
- Games: one list of the GBA and Game Boy games in the folder `Games` on the SD card. Saves are
  written by themselves, and a game goes on where you left off.
- After a freeze the log is saved to `/.rocknative/last-log.txt` at the next start.

## What is in this release

- A start menu and a guard that run before LightROM's Linux on the YP-R0.
- Rockbox that runs without Linux, started from `/.rocknative/rockbox.r0n` on the SD card.
- `make-rom.py`: builds the flash file from **your own** LightROM 4.6 `R0.ROM`.
  It builds `R0.ROM` (new) and `R0-original.ROM` (the way back).
- The SD card folder `.rocknative` (codecs, plugins, fonts, language files, stock themes).

## What is not in this release

- Nothing from Samsung or LightROM: no kernel, no MBoot, no `R0.ROM`. You bring your own.
- No Doom WADs, no game ROMs, no BIOS files, no music, no map data.
- No database files, no personal settings, no third-party themes.
- Not the game xrick: it has the original game data built in.

## How it starts

- Short Power: Rockbox.
- Middle button held from the start: the start menu.
- Power held for about 4 seconds, or cable in: LightROM.

## Known problems and open questions

- This exact Rockbox was used for a few hours on the real player. The games were tested in an emulator only.
- Saving is off until you create the empty file `/.rocknative/allow-writes`. Make a copy of your
  music before you do. The player's test write to the card worked.
- Radio and most plugins: not confirmed on the player.
- Charging is slow while Rockbox without Linux runs, and it is **not confirmed that it stops when the
  battery is full**. Charge in LightROM, and don't leave it on the cable unattended in Rockbox.
- The player's internal storage is not used in this release.
- Recovering a player that doesn't start at all: not tested.

## Licence

GPL v2 or later. See `COPYING`, `LICENSES.md`.
Source: https://github.com/Draita/rockbox-ypr0 (tag `v0.2-experimental`). `rockbox.r0n` and its files are built
from commit `1d9db18326`, the three game plugins from `4a5bea19bb`; the tag holds both.

## Checks

`SHA256SUMS` lists the hash of every file in the zip. The hash of the zip itself is in
the `.sha256` file next to it.
