#!/bin/sh
# The flash drivers alone, for the emulator. usage: build.sh OUT.elf
# Needs an ARM compiler: set CC if it isn't arm-elf-eabi-gcc.
cd "$(dirname "$0")" || exit 1
${CC:-arm-elf-eabi-gcc} -mcpu=arm1176jzf-s -marm -O2 -g -std=gnu11 -Wall \
    -Wextra -Werror -ffreestanding -fno-builtin -nostdlib -Wl,-Ttext=0x40008000 \
    -Wl,-e,flash_ypr0n_open -static -Wl,--build-id=none -Ishim -I../.. -I../../.. \
    shim/shim.c ../../../nfc-imx37.c ../../ftl-ypr0n.c ../../flash-ypr0n.c \
    -lgcc -o "$1"
