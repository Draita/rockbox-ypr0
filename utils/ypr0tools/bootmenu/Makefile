# ART: header with fonts and background, made by mkart.py
CROSS_COMPILE ?= arm-rockbox-linux-gnueabi-
ART ?= art.h
OUT ?= .
CFLAGS = -std=gnu99 -Os -Wall -Wextra -march=armv6 -marm -mfloat-abi=soft \
         -mno-unaligned-access

$(OUT)/bootmenu: $(OUT)/bootmenu.o
	$(CROSS_COMPILE)gcc -static $< -o $@
	$(CROSS_COMPILE)strip $@

$(OUT)/bootmenu.o: bootmenu.c $(ART)
	$(CROSS_COMPILE)gcc $(CFLAGS) -DART='"$(abspath $(ART))"' -c $< -o $@

clean:
	rm -f $(OUT)/bootmenu $(OUT)/bootmenu.o

.PHONY: clean
