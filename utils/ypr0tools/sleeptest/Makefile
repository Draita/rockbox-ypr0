CROSS_COMPILE ?= arm-rockbox-linux-gnueabi-
OUT ?= .
CFLAGS = -std=gnu99 -Os -Wall -Wextra -march=armv6 -marm -mfloat-abi=soft \
         -mno-unaligned-access $(EXTRA_CFLAGS)

$(OUT)/sleeptest: sleeptest.c font.h
	$(CROSS_COMPILE)gcc $(CFLAGS) -static $< -o $@
	$(CROSS_COMPILE)strip $@

clean:
	rm -f $(OUT)/sleeptest

.PHONY: clean
