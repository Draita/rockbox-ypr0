# Current Rockbox for the Samsung YP-R0, with speed changes and gpSP

Unofficial copy of [Rockbox](https://www.rockbox.org), based on `cd7a6c107f` (24 December 2026).
It is not made or supported by the Rockbox project.

**The version on this page starts on a real YP-R0 with LightROM 4.6.** Music, Doom, gpSP and waking the screen were tested
on a PC, running the player's program in an emulator. How well they run on the player itself, and
how long the battery lasts, hasn't been measured yet.

## Two versions
| | Runs on | Where |
|---|---|---|
| **With Linux** | the Linux of LightROM; nothing is flashed | this page |
| **Without Linux** (experimental) | the player's hardware directly, from the SD card | [release 0.2](https://github.com/Draita/rockbox-ypr0/releases/tag/v0.2-experimental) |

The version without Linux has deep sleep, a lower processor speed and voltage when idle, USB as a drive or
as a sound card for a PC, and one list for GBA and Game Boy games with saves that are written by themselves.

**It is tested on one single player, and installing it changes the part of the flash that holds the Linux
kernel. A failed flash can leave a player that doesn't start, and nobody here has tested how to recover
such a player.** Read its [install guide](https://github.com/Draita/rockbox-ypr0/blob/v0.2-experimental/INSTALL.md)
and [release notes](https://github.com/Draita/rockbox-ypr0/blob/v0.2-experimental/RELEASE-NOTES.md) first.

| Branch | What is in it |
|---|---|
| `main` | the version with Linux |
| `release-0.2` | the source of release 0.2 |
| `start-menu-0.1` | the source of the start menu in release 0.2 |
| `start-watch` | the newest version without Linux, also reads the internal storage; not fully tested |
| `debug-mode` | the same with a debug mode; not fully tested |
| `gpsp-sideways` | gpSP with the screen turned sideways |
| `usb-drive-menu` | a new start menu with USB Drive; not used on a player yet |
| `sleep-and-menu` | a sleep test and a menu for the version with Linux |

The rest of this page is about the version with Linux.

## What is different from Rockbox
| Change | Effect |
|---|---|
| One lasting thread for the kernel tick | No longer creates 100 threads a second; less processor work with the screen off |
| Buttons are read less often while the screen is off | Fewer system calls |
| No needless waits at startup | Rockbox itself starts in about 1.1 seconds on the player; Linux takes about 7 seconds before that |
| Fonts that are already loaded are not loaded again | Fixes a bug in Rockbox |
| Theme pictures are read in large pieces | Faster startup |
| Startup times are written to `.rockbox/boot_times.txt` | To find what is slow on the real player |
| Plugins get 16 MB of memory instead of 1 MB | Reserved when the first plugin needs it and given back afterwards. As a fixed 16 MB array Linux refused to start Rockbox |
| Fewer wake-ups while the screen is off | About 10% less processor time during music, 16% when paused, 34% when idle (measured in the emulator) |
| Panics and crashes are printed to stderr, with an error code | A panic stays on the screen for 5 seconds, so that a failed start can be explained |
| Doom fixes | Missing episode 4 menu picture; sprite crash on 64-bit builds |
| gpSP | Plays Game Boy Advance games (`.gba`). Speed on the player is unknown |

Parts of this, including the gpSP port, were written with Claude Code.

## Install
The player needs LightROM or another way to start Rockbox. Nothing is flashed.

1. Connect the player and copy its whole `.rockbox` folder (it may be hidden) to your computer.
   To go back, put that copy back.
2. Unpack a current Rockbox build for the Samsung YP-R0 from
   [rockbox.org](https://download.rockbox.org/daily/samsungypr0/rockbox-samsungypr0.zip) onto the player.
3. Copy the contents of `install/.rockbox` from here over it.

The files here belong together with a build that has plugin API 287. If plugins say they are
for another version, build everything yourself.

Coming from the 2016 build: in `config.cfg`, change `skip length: 2min` to `skip length: 120`.

Games are not included.

### Buttons in gpSP
| Button | Action |
|---|---|
| Menu / Back | A / B |
| Middle | Start |
| User + Middle | Select |
| User + Back / User + Menu | L / R |
| Power | Options, save states |

## Build it yourself
With an ARM Linux toolchain for the YP-R0 on your `PATH`, in an empty folder:

    /path/to/this/repo/tools/configure --target=samsungypr0 --type=n --ram=24
    make

gpSP is skipped if the toolchain has no C++ compiler.

## License
Rockbox is free software under the GNU GPL, version 2 or later, see `docs/COPYING`.
gpSP is under the GPL, version 2, see `apps/plugins/gpsp/core/COPYING`.
The source of the files in `install` is this branch.
