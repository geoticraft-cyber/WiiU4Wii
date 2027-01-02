# Starlet firmware. `make` -> armboot.bin, `make DEBUG=1` adds a USB Gecko log,
# `make PADS=0` leaves out Classic Controllers and the Wii U Pro Controller,
# `make OC=1` -> armboot-945.bin, which overclocks (at your own risk).
PADS ?= 1
DEVKITPRO ?= /opt/devkitpro
P := $(DEVKITPRO)/devkitARM/bin/arm-none-eabi-
B := build$(if $(DEBUG),-debug)$(if $(filter 0,$(PADS)),-nopads)$(if $(OC),-945)$(if $(PRETEND),-pretend)
C := -std=gnu11 -mbig-endian -mcpu=arm926ej-s -marm -Os -fomit-frame-pointer -ffunction-sections -fno-builtin -ffreestanding -Wall -DDEBUG=$(or $(DEBUG),0) -DOC=$(or $(OC),0) -DPADS=$(PADS) $(if $(PRETEND),-DOC_PRETEND)
L := -mbig-endian -mcpu=arm926ej-s -nostdlib -nostartfiles -Wl,--gc-sections -Wl,-n -Wl,--no-warn-rwx-segments
OUT := armboot$(if $(DEBUG),-debug)$(if $(filter 0,$(PADS)),-nopads)$(if $(OC),-945)$(if $(PRETEND),-pretend).bin
OBJ := $(addprefix $B/,start.o memory.o memory_asm.o utils_asm.o string.o main.o sd.o usb.o bt.o boot.o vsprintf.o $(if $(OC),oc.o dram.o))
VPATH := mini .
all: $(OUT)
$(OUT): $B/loader.bin $B/armboot.elf ; python3 mini/makebin.py $^ $@
$B/armboot.elf: $(OBJ) mini/mini.ld ; $Pgcc $L -Tmini/mini.ld -Wl,-Map,$B/armboot.map $(OBJ) -lgcc -o $@ && $Psize $@ && $Pstrip $@
$B/loader.bin: $(addprefix $B/l_,start.o stub.o utils.o string.o) elfloader/stub.ld ; $Pgcc $L -fpic -Telfloader/stub.ld $(filter %.o,$^) -lgcc -o $B/loader.elf && $Pobjcopy -O binary $B/loader.elf $@
$B/l_%.o: elfloader/%.c | $B ; $Pgcc $C -fpic -Ielfloader -fpermissive -w -c $< -o $@
$B/l_%.o: elfloader/%.S | $B ; $Pgcc $C -fpic -c $< -o $@
$B/%.o: oc/%.c | $B ; $Pgcc $C -Ioc -Imini -Dgecko_printf\(...\)=\(\(void\)0\) -c $< -o $@
$B/%.o: %.c hw.h ../source/mailbox.h | $B ; $Pgcc $C -Imini -c $< -o $@
$B/%.o: %.S | $B ; $Pgcc $C -Imini -c $< -o $@
$B: ; mkdir -p $@
clean: ; rm -rf build build-* armboot.bin armboot-*.bin
