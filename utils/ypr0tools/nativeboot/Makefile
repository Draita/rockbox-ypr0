# Programs for the player: any static ARM toolchain. Modules: they don't need
# the kernel's source, see kmod.h.
CROSS_COMPILE ?= arm-rockbox-linux-gnueabi-
KCC ?= $(CROSS_COMPILE)
HOSTCC ?= gcc
OUT ?= .
INFO = ../../../firmware/target/arm/imx37/ypr0n

CFLAGS = -std=gnu99 -Os -Wall -Wextra -march=armv6 -marm -mfloat-abi=soft \
         -mno-unaligned-access $(EXTRA_CFLAGS)
# The kernel knows only 4 kinds of relocation (c001f258), so no PREL31 from
# unwind tables and no MOVW. armv6k for clrex and cps.
KCFLAGS = -std=gnu99 -Os -Wall -Wextra -march=armv6k -marm -mfloat-abi=soft \
          -mno-unaligned-access -ffreestanding -fno-pic -fno-common \
          -fno-stack-protector -fno-asynchronous-unwind-tables \
          -fno-unwind-tables -fno-builtin -fno-strict-aliasing \
          -fno-delete-null-pointer-checks -fno-tree-loop-distribute-patterns

PROGRAMS = $(addprefix $(OUT)/,nativeboot nativelog memdump)
MODULES = $(addprefix $(OUT)/,r0native.ko sleepfix.ko idlefix.ko)

all: $(PROGRAMS) $(MODULES) $(OUT)/mkr0n

$(PROGRAMS): $(OUT)/%: %.c font.h r0native.h $(INFO)/loader-info.h $(INFO)/ramlog.h
	$(CROSS_COMPILE)gcc $(CFLAGS) -static $< -o $@
	$(CROSS_COMPILE)strip $@

$(OUT)/r0native.ko: $(OUT)/r0native.o $(OUT)/handover.o
$(OUT)/sleepfix.ko: $(OUT)/sleepfix.o
$(OUT)/idlefix.ko: $(OUT)/idlefix.o
$(MODULES):
	$(KCC)ld -r -o $@ $^
	$(KCC)strip --strip-debug --remove-section=.comment \
	    --remove-section=.note.GNU-stack --remove-section=.ARM.attributes $@

$(OUT)/%.o: %.c kmod.h r0native.h handover.h $(INFO)/loader-info.h $(INFO)/ramlog.h
	$(KCC)gcc $(KCFLAGS) -c $< -o $@
$(OUT)/%.o: %.S handover.h $(INFO)/loader-info.h
	$(KCC)gcc $(KCFLAGS) -c $< -o $@

$(OUT)/mkr0n: mkr0n.c r0native.h $(INFO)/loader-info.h
	$(HOSTCC) -std=gnu99 -O2 -Wall -Wextra $< -o $@

clean:
	rm -f $(PROGRAMS) $(MODULES) $(OUT)/*.o $(OUT)/mkr0n

.PHONY: all clean
.SECONDARY:
