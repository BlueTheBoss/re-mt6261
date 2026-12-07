CROSS   ?= arm-none-eabi-
CC      := $(CROSS)gcc
LD      := $(CROSS)ld
OBJCOPY := $(CROSS)objcopy

# The SRAM image intentionally puts code, data and stack in one RWX segment.
# Suppress the cosmetic linker warning when the installed binutils supports it.
LD_RWX_FLAG := $(shell $(LD) --help 2>/dev/null | grep -q -- '--no-warn-rwx-segments' && echo -Wl,--no-warn-rwx-segments)

# -flto is used for both RAM and flash builds: whole-program optimization
# produces tighter code for the boot sequence (PLL relock timing, RTC latch,
# PMIC register bashing), which matters for battery-only boot where voltage
# sags during these operations.  Sources include their layer explicitly
# ("hal/lcd.h"), so the only include root is the firmware directory itself.
CFLAGS  := -march=armv5te -mthumb -mthumb-interwork -Os -flto -Wall -Wextra -ffreestanding -nostdlib -I.
RAM_CFLAGS := $(CFLAGS)
LDFLAGS := -nostdlib -lgcc -flto $(LD_RWX_FLAG)
RAM_LDFLAGS := $(LDFLAGS)

# Layer 1 + 2 glue: CPU/boot bring-up and the superloop (main.c is the
# composition root until Phase B/C split it). Hardware drivers come from hal/.
RAM_SRCS := boot/start.S hal/usb_serial.c hal/lcd.c main.c

# Layer 3 HAL + Layer 4 services/apps.  (FreeRTOS kernel reverted: the
# scheduler/IRQ integration broke flash boot; kernel/ sources remain in
# tree but are not linked.)
FLASH_SRCS := $(RAM_SRCS) \
              services/fonts.c \
              hal/keypad.c \
              hal/sd.c hal/audio.c services/log.c

.PHONY: all clean check-layers

all: check-layers build/fw_ram.bin build/fw_flash_gfh.bin

build:
	mkdir -p build

check-layers:
	python3 tools/check_layers.py .

build/fw_ram.elf: $(RAM_SRCS) boot/ram.ld | build
	$(CC) $(RAM_CFLAGS) -T boot/ram.ld $(RAM_SRCS) -o $@ $(RAM_LDFLAGS)

build/fw_ram.bin: build/fw_ram.elf
	$(OBJCOPY) -O binary $< $@

build/fw_flash.elf: $(FLASH_SRCS) boot/flash.ld | build
	$(CC) $(CFLAGS) -DFLASH_BUILD -T boot/flash.ld $(FLASH_SRCS) -o $@ $(LDFLAGS)

build/fw_flash.bin: build/fw_flash.elf
	$(OBJCOPY) -O binary $< $@

build/fw_flash_gfh.bin: build/fw_flash.bin ../dump.bin boot/mk_gfh.py
	python3 boot/mk_gfh.py ../dump.bin $< $@

clean:
	rm -rf build
