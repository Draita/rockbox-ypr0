Start menu for the Samsung YP-R0, meant to run from a script just before
Rockbox: `bootmenu <menu.txt> <choice-file> [now]`. Without the User button held
it exits at once, except with `now`, for a second menu.

- `menu.txt`: one `name|action` per line, at most 8, action `[A-Za-z0-9._-]`,
  lines with `#` are comments
- exit code 0: no choice, 10: action written to the choice file, 1: error
- build: `make CROSS_COMPILE=... OUT=dir` (static, needs a libc for Linux
  2.6.24 or older)
- `art.h` holds the fonts and background: `mkart.py art.h`. For a theme's own
  fonts and picture: `mkart.py my.h big.fnt small.fnt picture.bmp`, then
  `make ART=my.h`
