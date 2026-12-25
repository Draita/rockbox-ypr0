# Current Rockbox for the Samsung YP-R0, with speed changes and gpSP

Unofficial copy of [Rockbox](https://www.rockbox.org), based on `cd7a6c107f` (24 December 2026).
It is not made or supported by the Rockbox project.

**Not yet tried on a real player.** Everything was tested on a PC, running the player's
own system files under an ARM emulator. Keep a way back (see below).

## What is different from Rockbox
| Change | Effect |
|---|---|
| One lasting thread for the kernel tick | No longer creates 100 threads a second; less processor work with the screen off |
| Buttons are read less often while the screen is off | Fewer system calls |
| No needless waits at startup | Rockbox's own startup went from about 1.6 to 0.25 seconds in the emulator |
| Fonts that are already loaded are not loaded again | Fixes a bug in Rockbox |
| Theme pictures are read in large pieces | Faster startup |
| Startup times are written to `.rockbox/boot_times.txt` | To find what is slow on the real player |
| Plugins get 16 MB of memory instead of 1 MB | Only used while a plugin needs it, given back afterwards |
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
