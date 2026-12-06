CROSS   ?= arm-none-eabi-
CC      := $(CROSS)gcc
LD      := $(CROSS)ld
OBJCOPY := $(CROSS)objcopy

# The SRAM image intentionally puts code, data and stack in one RWX segment.
# Suppress the cosmetic linker warning when the installed binutils supports it.
LD_RWX_FLAG := $(shell $(LD) --help 2>/dev/null | grep -q -- '--no-warn-rwx-segments' && echo -Wl,--no-warn-rwx-segments)

# -flto keeps the 10 KB SRAM image (code + .data + .bss + stack) well clear of
# the verified 0x7000B000 ceiling while still allowing .ramfunc attributes.
CFLAGS  := -march=armv5te -mthumb -mthumb-interwork -Os -flto -Wall -Wextra -ffreestanding -nostdlib -Iinclude
LDFLAGS := -nostdlib -lgcc -flto $(LD_RWX_FLAG)

SRCS    := src/start.S src/usb_serial.c src/lcd.c src/main.c

.PHONY: all clean

all: build/fw_ram.bin build/fw_flash_gfh.bin

build:
	mkdir -p build

build/fw_ram.elf: $(SRCS) ram.ld | build
	$(CC) $(CFLAGS) -T ram.ld $(SRCS) -o $@ $(LDFLAGS)

build/fw_ram.bin: build/fw_ram.elf
	$(OBJCOPY) -O binary $< $@

build/fw_flash.elf: $(SRCS) flash.ld | build
	$(CC) $(CFLAGS) -T flash.ld $(SRCS) -o $@ $(LDFLAGS)

build/fw_flash.bin: build/fw_flash.elf
	$(OBJCOPY) -O binary $< $@

build/fw_flash_gfh.bin: build/fw_flash.bin ../dump.bin tools/mk_gfh.py
	python3 tools/mk_gfh.py ../dump.bin $< $@

clean:
	rm -rf build
