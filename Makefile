# Build with devkitPPC, libogc, wut headers and ppc-zlib installed.
DEVKITPRO ?= /opt/devkitpro
DEVKITPPC ?= $(DEVKITPRO)/devkitPPC
CC   := $(DEVKITPPC)/bin/powerpc-eabi-gcc
ARCH := -mrvl -mcpu=750 -meabi -mhard-float
CFLAGS := -include source/clock.h -O2 -g -std=gnu17 -Wall -Wno-misleading-indentation -DGEKKO $(ARCH) -MMD \
          -I$(DEVKITPRO)/libogc/include -I$(DEVKITPRO)/portlibs/ppc/include -isystem $(DEVKITPRO)/wut/include
ifdef WATCH
CFLAGS += -DWATCH
endif
ifdef CORES
CFLAGS += -DCORES
endif
CFLAGS += $(DEF)                        # e.g. DEF=-DPOOL=1048576, to try something
ifdef X
CFLAGS += -D$(X)
endif
ifdef PROF
CFLAGS += -DPROF
endif
ifdef SOFTDRAW
CFLAGS += -DSOFTDRAW                   # development: also draw retail titles in software, to compare with
endif
LIBS := -L$(DEVKITPRO)/libogc/lib/wii -L$(DEVKITPRO)/portlibs/ppc/lib -lwiiuse -lbte -lfat -lz -lzstd -logc -lm
OBJ  := $(patsubst source/%.c,build/%.o,$(wildcard source/*.c)) $(patsubst source/%.S,build/%.o,$(wildcard source/*.S)) \
        build/fat/ff.o build/fat/ffunicode.o build/fat/fat_driver.o      # in place of the ones in libfat: with exFAT

all: boot.dol
boot.dol: build/wiiu4wii.elf ; $(DEVKITPRO)/tools/bin/elf2dol $< $@
build/wiiu4wii.elf: $(OBJ) ; $(CC) $(ARCH) -g -Wl,-Map,build/wiiu4wii.map $(OBJ) $(LIBS) -o $@
build/%.o: source/%.c | build/fat ; $(CC) $(CFLAGS) -c $< -o $@
build/%.o: source/%.S | build/fat ; $(CC) $(ARCH) -c $< -o $@
build-arm/%.o: source/%.S | build-arm/fat ; $(CC) $(ARCH) -c $< -o $@
# Runs inside page faults: must leave the FPU alone.
KEEP := $(foreach n,14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31,-ffixed-fr$(n))
%/latte.o: CFLAGS += $(KEEP)
%/ff.o %/ffunicode.o %/fat_driver.o: CFLAGS += -Isource/fat -DFF_MAX_SS=4096 -DLIBDVM_BUFFER_ALIGN=32
build/fat build-arm/fat: ; mkdir -p $@

# Without IOS: our own Starlet firmware plus the emulator, for BootMii.
OBJ2 := $(patsubst build/%,build-arm/%,$(OBJ))
bootmii: ppcboot.elf starlet/armboot.bin
starlet/armboot.bin: FORCE ; $(MAKE) -C starlet armboot.bin
ppcboot.elf: build-arm/wiiu4wii.elf ; $(DEVKITPPC)/bin/powerpc-eabi-objcopy -S $< $@
build-arm/wiiu4wii.elf: $(OBJ2) ; $(CC) $(ARCH) -g -Wl,-Map,build-arm/wiiu4wii.map $(OBJ2) $(filter-out -lwiiuse -lbte,$(LIBS)) -o $@
build-arm/%.o: source/%.c | build-arm/fat ; $(CC) $(CFLAGS) -DARMBOOT -c $< -o $@
VMO := $(addprefix build-arm/,vm.o vm_asm.o cpage.o cpage_ppc.o starlet_io.o fat/ff.o fat/ffunicode.o fat/fat_driver.o)
test-swap: tests/swap/swap.elf
tests/swap/swap.elf: tests/swap/swap.c $(VMO) ; $(CC) $(CFLAGS) -DARMBOOT $(TEST) $^ $(filter-out -lwiiuse -lbte,$(LIBS)) -o $@
test-disk: tests/disk/disk.elf
tests/disk/disk.elf: tests/disk/disk.c source/starlet_io.c | build-arm/fat ; $(CC) $(CFLAGS) -DARMBOOT $^ $(filter-out -lwiiuse -lbte,$(LIBS)) -o $@
test-blk: tests/blk/blk.elf
tests/blk/blk.elf: tests/blk/blk.c source/starlet_io.c | build-arm/fat ; $(CC) $(CFLAGS) -DARMBOOT $^ $(filter-out -lwiiuse -lbte,$(LIBS)) -o $@
FORCE:
clean: ; rm -rf build build-arm boot.dol ppcboot.elf
.PHONY: all clean bootmii FORCE
-include $(OBJ:.o=.d) $(OBJ2:.o=.d)
