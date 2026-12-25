# Rockbox for the Samsung YP-R0, with fixes

Unofficial copy of [Rockbox](https://www.rockbox.org) with fixes for the Samsung YP-R0.
It is not made or supported by the Rockbox project.

## Branches
| Branch | Based on | For |
|---|---|---|
| `main` | `0f89b04`, 28 June 2016 | The Rockbox build that comes with LightROM 4.6FX |
| `doom-fixes` | current Rockbox | Fixes that current Rockbox still needs |

## What is fixed in `main`
- **Doom hung after "Play Game".** Its clock never started on this player.
  Rockbox fixed the cause in 2020, but the 2016 build doesn't have that fix.
- **"New Game" failed in some Ultimate Doom versions.** Their game file has no
  menu picture for episode 4. The title is now shown as text.

Tested in the Rockbox simulator, **not yet on a real player**.

## Install the fixed Doom
Only for Rockbox build `0f89b04`. You can see your version on the player under
System > Rockbox Info. Other versions may refuse to load the file.

1. Connect the player and open its `.rockbox` folder (it may be hidden).
2. Make a copy of `rocks/games/doom.rock`, so you can go back.
3. Copy `install/.rockbox/rocks/games/doom.rock` over the old one.
4. Put your own game file (for example `doomu.wad` or `plutonia.wad`) and
   [`rockdoom.wad`](https://www.rockbox.org/wiki/PluginDoom) in `.rockbox/doom`.
   Game files are not included here.

### Buttons in Doom
| Button | Action |
|---|---|
| Up, Down, Left, Right | Walk and turn |
| Middle | Shoot |
| Menu | Open doors |
| User | Switch weapon |
| Back | Doom's menu |
| Power (short press) | Confirm in Doom's menu |

## Build it yourself
With an ARM Linux toolchain for the YP-R0 on your `PATH`, in an empty folder:

    /path/to/this/repo/tools/configure --target=samsungypr0 --type=n --ram=64
    make

## License
Rockbox is free software under the GNU GPL, version 2 or later. See `docs/COPYING`.
The source of `install/.rockbox/rocks/games/doom.rock` is this branch.
