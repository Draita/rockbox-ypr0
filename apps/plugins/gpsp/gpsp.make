#             __________               __   ___.
#   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
#   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
#   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
#   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
#                     \/            \/     \/    \/            \/
#
# The core is C and C++ with its own headers and the system's libc, so it does
# not see Rockbox's include paths. Only rockbox.c and native.c are ordinary
# plugin files. Without an operating system native.c is the libc, the cache for
# translated code is part of the plugin, and the toolchain only has to have the
# headers of a libc.

GPSP_SRCDIR := $(APPSDIR)/plugins/gpsp
GPSP_OBJDIR := $(BUILDDIR)/apps/plugins/gpsp
GPSP_CORE   := $(GPSP_SRCDIR)/core

# Part of the core is C++, which not every Rockbox toolchain can build
GPSP_CXX := $(patsubst %gcc,%g++,$(lastword $(CC)))
ifneq ($(shell command -v $(GPSP_CXX) 2>/dev/null),)
ROCKS += $(GPSP_OBJDIR)/gpsp.rock
else
$(warning gpsp is skipped: $(GPSP_CXX) not found)
endif

GPSP_CSRC := main.c gba_memory.c savestate.c input.c sound.c cheats.c memmap.c \
    serial.c gbp.c rfu.c serial_proto.c gba_cc_lut.c cpu_threaded.c \
    libretro/libretro.c libretro/libretro-common/compat/compat_strl.c
GPSP_OBJ := $(GPSP_OBJDIR)/rockbox.o \
    $(addprefix $(GPSP_OBJDIR)/core/,$(GPSP_CSRC:.c=.o) video.o cpu.o \
        bios_data.o arm/arm_stub.o)
OTHER_SRC += $(GPSP_SRCDIR)/rockbox.c

ifeq ($(MODELNAME),samsungypr0n)
GPSP_OBJ += $(GPSP_OBJDIR)/native.o $(GPSP_OBJDIR)/blit.o
OTHER_SRC += $(GPSP_SRCDIR)/native.c $(GPSP_SRCDIR)/blit.S
GPSP_LIB := $(TLSFLIB)
GPSP_PLATFORM := -DROCKBOX_NATIVE -fno-pic
# Drawing is about half of the work, this makes it a fifth faster
$(GPSP_OBJDIR)/core/video.o: GPSP_FLAGS += -O3
else
GPSP_PLATFORM := -DMMAP_JIT_CACHE
endif

GPSP_FLAGS := $(filter -m%,$(GCCOPTS)) -marm -O2 -fomit-frame-pointer -ffast-math \
    -fno-strict-aliasing -fvisibility=hidden -fno-stack-protector \
    -fno-asynchronous-unwind-tables -w -U_FORTIFY_SOURCE -D_GNU_SOURCE \
    -DARM_ARCH -DARM11 -DHAVE_DYNAREC $(GPSP_PLATFORM) -DSMALL_TRANSLATION_CACHE \
    -DINLINE=inline -DFRONTEND_SUPPORTS_RGB565 -D__LIBRETRO__ \
    -I$(GPSP_CORE) -I$(GPSP_CORE)/libretro \
    -I$(GPSP_CORE)/libretro/libretro-common/include

$(GPSP_OBJDIR)/gpsp.rock: $(GPSP_OBJ) $(GPSP_LIB)

$(GPSP_OBJDIR)/core/%.o: $(GPSP_CORE)/%.c
	$(SILENT)mkdir -p $(dir $@)
	$(call PRINTS,CC $(subst $(ROOTDIR)/,,$<))$(CC) $(GPSP_FLAGS) -include $(GPSP_SRCDIR)/compat.h -std=gnu11 -c $< -o $@

$(GPSP_OBJDIR)/core/%.o: $(GPSP_CORE)/%.cc
	$(SILENT)mkdir -p $(dir $@)
	$(call PRINTS,CXX $(subst $(ROOTDIR)/,,$<))$(patsubst %gcc,%g++,$(CC)) $(GPSP_FLAGS) \
		-std=gnu++11 -fno-exceptions -fno-rtti -c $< -o $@

$(GPSP_OBJDIR)/core/%.o: $(GPSP_CORE)/%.S
	$(SILENT)mkdir -p $(dir $@)
	$(call PRINTS,AS $(subst $(ROOTDIR)/,,$<))cd $(GPSP_CORE) && $(CC) $(GPSP_FLAGS) -c $< -o $@
