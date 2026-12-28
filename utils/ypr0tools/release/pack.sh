#!/bin/sh
# pack.sh <version> <build folder with rockbox-full.zip> <menu.bin> <output folder>
# Makes the release zip and its .sha256. Nothing is published here.
set -eu
here=$(cd "$(dirname "$0")" && pwd); src=$(cd "$here/../../.." && pwd)
version=$1; build=$(cd "$2" && pwd); menu=$3; mkdir -p "$4"; out=$(cd "$4" && pwd)
name=rockbox-ypr0-start-menu-$version
start=$src/utils/ypr0tools/startmenu
# The only guard and menu that ran on a player. New ones: test them there first, then change these.
echo "0cc4438441ee40df69c643e0560abf94dd35abfc38f083c0f5cff8edc5b410ea  $start/guard/guard-c.bin
a53479a61f3d83408ecdea185676a19a49cd9fe1344fb5a96f02b70ac364761a  $menu" | sha256sum -c -

tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
top=$tmp/$name; mkdir -p "$top/guard" "$top/menu" "$top/sdcard"
cp "$src/INSTALL.md" "$src/RELEASE-NOTES.md" "$here/LICENSES.md" "$start/make-rom.py" "$top/"
cp "$src/docs/COPYING" "$top/COPYING"
for f in guard-c.bin guard.S guard.h build.sh text.bin mkguard.py; do cp "$start/guard/$f" "$top/guard/"; done
cp "$menu" "$top/menu/menu.bin"
unzip -q "$build/rockbox-full.zip" -d "$top/sdcard"
r=$top/sdcard/.rocknative
# xrick has the original game's data built in; the licence of these fonts isn't clear
rm -f "$r/rocks/games/xrick.rock" "$r"/fonts/*Corporate-Logo* "$r"/fonts/*DroidSans*
# Not for players: the debug map, a script for the Linux version, and the marker that keeps this folder out of the music database
rm -rf "$r/debug" "$r/rockbox.sh" "$r/database.ignore"
python3 "$here/check-release.py" "$top"
(cd "$top" && find . -type f | sed 's,^\./,,' | LC_ALL=C sort | xargs -d '\n' sha256sum -b > "$tmp/sums")
mv "$tmp/sums" "$top/SHA256SUMS"
(cd "$tmp" && find "$name" -type f -exec touch -d '2000-01-01 00:00 UTC' {} + &&
    rm -f "$out/$name.zip" && find "$name" -type f | LC_ALL=C sort | TZ=UTC zip -q -9 -X "$out/$name.zip" -@)
(cd "$out" && sha256sum -b "$name.zip" | tee "$name.zip.sha256")
