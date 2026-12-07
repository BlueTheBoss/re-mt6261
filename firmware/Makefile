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

RAM_SRCS   := src/start.S src/usb_serial.c src/lcd.c src/main.c
FLASH_SRCS := $(RAM_SRCS) src/renderer.c src/fonts.c src/ui_frame.c src/keypad.c src/ui_home.c src/ui_tree.c src/ui_apps.c src/ui_time.c src/ui_misc.c src/ui_phone.c src/ui_eng.c src/ui_math.c src/ui_notes.c src/ui_games.c src/ui_settings.c src/ui_tools.c src/sd.c src/audio.c src/log.c

.PHONY: all clean

all: build/fw_ram.bin build/fw_flash_gfh.bin

build:
	mkdir -p build

build/fw_ram.elf: $(RAM_SRCS) ram.ld | build
	$(CC) $(CFLAGS) -T ram.ld $(RAM_SRCS) -o $@ $(LDFLAGS)

build/fw_ram.bin: build/fw_ram.elf
	$(OBJCOPY) -O binary $< $@

build/fw_flash.elf: $(FLASH_SRCS) flash.ld | build
	$(CC) $(CFLAGS) -DFLASH_BUILD -T flash.ld $(FLASH_SRCS) -o $@ $(LDFLAGS)

build/fw_flash.bin: build/fw_flash.elf
	$(OBJCOPY) -O binary $< $@

build/fw_flash_gfh.bin: build/fw_flash.bin ../dump.bin tools/mk_gfh.py
	python3 tools/mk_gfh.py ../dump.bin $< $@

clean:
	rm -rf build
