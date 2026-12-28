#!/bin/sh
# build.sh <folder>: guard-c, -d (.elf, .bin) there, for mkguard.py pack.
# First: mkguard.py text ../../../fonts/16-Adobe-Helvetica-Bold.bdf <folder>/text.bin <lines>
set -e
here=$(cd "$(dirname "$0")" && pwd); out=$1; cross=${CROSS:-arm-linux-gnueabi-}
for v in c:2 d:3; do
    n=$out/guard-${v%:*}
    ${cross}gcc -undef -Ulinux -Uunix -nostdlib -static -mcpu=arm1176jz-s -Wa,-I"$out" -DVARIANT=${v#*:} \
        -DTEXT_ROWS=48 -Wl,--build-id=none,-Ttext=0x4011a000,-e,guard \
        -o "$n.elf" "$here/guard.S"
    ${cross}objcopy -O binary "$n.elf" "$n.bin"
    # Looks at the final bytes, not at the source
    ${cross}objdump -D -b binary -m arm --adjust-vma=0x4011a000 "$n.bin" > "$n.dis"
    ${cross}nm -n "$n.elf" > "$n.nm"
done
