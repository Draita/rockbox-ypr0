#!/bin/sh
# Start menu for the YP-R0:  build.sh <build folder>
#   menu.bin        the program, linked for 0x41000000: the part for the image
#   startmenu.r0n   the same bytes behind wrap.S, for nativeboot, stage 1
set -e
src=$(cd "$(dirname "$0")/../../.." && pwd)
tools=$src/utils/ypr0tools
mkdir -p "$1"; cd "$1"
[ -f Makefile ] || "$src/tools/configure" --target=samsungypr0n --type=b --ram=64 \
    --compiler-prefix=arm-linux-gnueabi- > configure.log 2>&1 < /dev/null
make -j3 EXTRA_DEFINES="-DBOOTLOADER -ffunction-sections -fdata-sections -DYPR0N_MENU" \
    "$PWD/bootloader.bin"
cp bootloader.bin menu.bin
arm-linux-gnueabi-gcc -c -I. -Wa,-I. "$tools/startmenu/wrap.S" -o wrap.o
arm-linux-gnueabi-ld -Ttext=0x40008000 --build-id=none wrap.o -o wrap.elf
arm-linux-gnueabi-objcopy -O binary -j .text wrap.elf wrap.bin
gcc -o mkr0n "$tools/nativeboot/mkr0n.c"
./mkr0n wrap.bin startmenu.r0n
arm-linux-gnueabi-nm bootloader.elf > menu.sym
# The same bytes in both, and nothing of the internal flash (rule 1)
size=$(wc -c < menu.bin)
cmp menu.bin "$(tail -c +$((0x$(arm-linux-gnueabi-nm wrap.elf | sed -n 's/ t menu$//p') - 0x40008000 + 1)) wrap.bin |
    head -c $size > part.bin; echo part.bin)"
if od -An -v -tx4 -w4 menu.bin | grep -E '7fff[01]|e3fdb'; then
    echo "flash address in the menu"; exit 1
fi
echo "$size bytes, the same in both, no flash address"
