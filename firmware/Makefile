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
# Build identity shown by `ver`, the About screen and the boot splash
# (version.h supplies fallbacks for host builds). --short=7 keeps the
# About value a fixed width; override on the command line to reproduce
# an old build: make GIT_HASH=abc1234 BUILD_DATE=2026-12-20
GIT_HASH   ?= $(shell git rev-parse --short=7 HEAD 2>/dev/null || echo unknown)
BUILD_DATE ?= $(shell date -u +%Y-%m-%d)
VER_DEFS   := -DGIT_HASH='"$(GIT_HASH)"' -DBUILD_DATE='"$(BUILD_DATE)"'
CFLAGS  := -march=armv5te -mthumb -mthumb-interwork -Os -flto -Wall -Wextra -ffreestanding -nostdlib -fno-builtin -I. -Ikernel/include $(VER_DEFS)
# SFI NOR write driver. Its code runs from PSRAM (.psram_text), so
# NOR_WRITE=1 costs no SRAM. Enabled by default so settings persist
# (ui_power A/B slots); writes stay pool-range-checked, and a failed
# SFI sequence fails safe (save reports NOT SAVED, RAM stays in charge).
# Override for read-only builds: make NOR_WRITE=0
# NOTE: the define lives in the per-image CFLAGS below, not in CFLAGS:
# (:= capture meant a post-capture CFLAGS += silently never reached the
# compile). Flash-window images (flash.ld: PSRAM region + irq_init copy
# path + mem.S) take NOR_WRITE_ENABLE=$(NOR_WRITE). RAM-window images
# (ram.ld, fw_ram/fw_ram_sched) pin it to 0: they have no PSRAM
# mapping/copy path, and with =1 LTO inlines sfi_ensure_init (via the
# nor_jedec() call in main.c) into .text -- dragging in a memcpy the
# RAM link cannot resolve and ~0.8 KB that blows the 512 B SVC stack
# assert. Their NOR probes are FLASH_BUILD-guarded; nor_read works and
# nor_jedec() returns the stub 0 there, as before.
NOR_WRITE ?= 1
# Flash (XIP) images get -O2: the slot has ~2 MB spare and uncached XIP
# makes instruction count matter. The 10 KB SRAM bring-up images stay
# -Os (they overflow at -O2); RAM-sched appends -Oz.
# -fno-strict-aliasing: the HAL does register/pointer casts.
FLASH_CFLAGS := $(CFLAGS) -O2 -fno-strict-aliasing -DNOR_WRITE_ENABLE=$(NOR_WRITE)
RAM_CFLAGS := $(CFLAGS) -DNOR_WRITE_ENABLE=0
LDFLAGS := -nostdlib -lgcc -flto $(LD_RWX_FLAG)
RAM_LDFLAGS := $(LDFLAGS)

# Layer 1 + 2 glue: CPU/boot bring-up and the superloop (main.c is
# the composition root). Hardware drivers come from hal/.
RAM_SRCS := boot/start.S hal/usb_serial.c hal/lcd.c hal/torch.c hal/nor.c main.c

# Layer 3 HAL + Layer 4 services + FreeRTOS kernel (flash build).
FLASH_SRCS := $(RAM_SRCS) \
              hal/pmu.c hal/headset.c \
              hal/keypad.c hal/i2c.c hal/btif.c hal/fm.c \
              hal/sd.c hal/audio.c hal/audio_pcm.c hal/irq.c services/log.c services/bus.c services/settings.c services/scene.c services/lapdm.c services/store.c \
              services/audio_wav.c services/inflate.c services/img_dec.c \
              services/ui_core.c services/ui_input.c services/ui_power.c services/ui_shell.c \
              services/widgets.c services/popup.c \
              services/sha1.c services/auth2fa.c services/alarm.c services/pomodoro.c services/sci_math.c \
              apps/apps.c apps/app_calc.c apps/app_clock.c apps/app_calendar.c \
              apps/app_games.c apps/app_auth.c apps/app_sysmon.c apps/app_files.c \
              apps/app_phonebook.c apps/app_notes.c apps/app_meditation.c \
              apps/app_reader.c apps/app_photos.c apps/app_music.c \
              kernel/port/port.c kernel/port/port_arm.S kernel/port/mem.S kernel/tasks.c kernel/queue.c kernel/semaphore.c

# RAM scheduler test: FLASH_BUILD code linked into the SRAM window with a
# trimmed heap/log so it fits 10 KB.  Excludes sd/audio/fonts/queue stubs.
RAM_SCHED_SRCS := boot/start.S hal/usb_serial.c hal/irq.c \
                  kernel/port/port.c kernel/port/port_arm.S kernel/port/mem.S kernel/tasks.c main.c
RAM_SCHED_CFLAGS := $(CFLAGS) -DFLASH_BUILD -DRAM_SCHED_TEST -DENABLE_SCHEDULER -DNOR_WRITE_ENABLE=0 -DconfigTOTAL_HEAP_SIZE=512u -DSCHED_STACK_HB=40u -DSCHED_STACK_USB=40u -Oz

# One-shot PSRAM history dumper (docs/STOCK_RE.md §14): flash-booted payload
# that streams the LZMA preset-dict history buffer over USB. Not in `all`.
DUMP_SRCS := boot/start.S hal/usb_serial.c dump_main.c

.PHONY: all clean check check-layers test-lfn test-cfg test-ftl test-img test-apps test-totp test-bus test-settings test-log test-scene test-widgets test-sci-math test-store

# One gate for CI and local use. The tests are listed explicitly (not via
# a wildcard) so a renamed or skipped test fails loudly instead of
# silently disappearing from the run.
check: check-layers test-lfn test-cfg test-ftl test-img test-apps test-totp test-bus test-settings test-log test-scene test-widgets test-sci-math test-store

HOSTCC ?= gcc
# Host unit test for the LFN assembler (hal/fat_lfn.h) -- runs on the PC,
# not linked into any firmware image.
test-lfn: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. tools/test_fat_lfn.c -o build/test_fat_lfn
	./build/test_fat_lfn

# Host unit test for the A/B settings-slot logic (services/cfg_slot.h).
test-cfg: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. tools/test_cfg_slot.c -o build/test_cfg_slot
	./build/test_cfg_slot

# Host regression test: the real FTL/FAT12 reader in hal/nor.c against
# the tracked dump.bin (MBR-aware BPB lookup + wrap-safe sequence compare).
test-ftl: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -DFLASH_BUILD -DNOR_HOST_TEST -I. \
		tools/test_ftl_reader.c hal/nor.c -o build/test_ftl_reader
	./build/test_ftl_reader ../dump.bin

test-img: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. tools/test_img_dec.c \
		services/inflate.c services/img_dec.c -o build/test_img_dec
	./build/test_img_dec

# Host unit test for the alarm + pomodoro logic (services/alarm.c,
# services/pomodoro.c). Not linked into any firmware image yet.
test-apps: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. tools/test_apps.c \
		services/alarm.c services/pomodoro.c -o build/test_apps
	./build/test_apps

# Host unit test for SHA-1 + 2FA/TOTP (services/sha1.c, services/auth2fa.c).
test-totp: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. tools/test_totp.c \
		services/sha1.c services/auth2fa.c -o build/test_totp
	./build/test_totp

# Host unit test for the static message bus + service registry
# (services/bus.c).
test-bus: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. tools/test_bus.c \
		services/bus.c -o build/test_bus
	./build/test_bus

# Host unit test for the keyed settings service (services/settings.c);
# ui_cfg()/sys_cfg_save() are stubbed by the test.
test-settings: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. tools/test_settings.c \
		services/settings.c services/bus.c -o build/test_settings
	./build/test_settings

# Host unit test for the scene/app registry (services/scene.c).
test-scene: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. tools/test_scene.c \
		services/scene.c -o build/test_scene
	./build/test_scene

# Host unit test for the OS log (services/log.c): retention across a
# simulated reset, levels, module overrides and the SD flush.
test-log: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. -DFLASH_BUILD tools/test_log.c \
		services/log.c -o build/test_log
	./build/test_log

test-widgets: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. tools/test_widgets_popup.c \
		services/widgets.c services/popup.c -o build/test_widgets_popup
	./build/test_widgets_popup

test-sci-math: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. tools/test_sci_math.c \
		services/sci_math.c -o build/test_sci_math
	./build/test_sci_math

# Host unit test for the versioned record store (services/store.c).
test-store: | build
	$(HOSTCC) -std=c99 -Wall -Wextra -I. tools/test_store.c \
		services/store.c -o build/test_store
	./build/test_store

all: check-layers build/fw_ram.bin build/fw_flash_gfh.bin

build:
	mkdir -p build

check-layers:
	python3 tools/check_layers.py .

build/fw_ram.elf: $(RAM_SRCS) boot/ram.ld | build
	$(CC) $(RAM_CFLAGS) -T boot/ram.ld $(RAM_SRCS) -o $@ $(RAM_LDFLAGS)

build/fw_ram.bin: build/fw_ram.elf
	$(OBJCOPY) -O binary $< $@

build/fw_ram_sched.elf: $(RAM_SCHED_SRCS) boot/ram.ld | build
	$(CC) $(RAM_SCHED_CFLAGS) -T boot/ram.ld $(RAM_SCHED_SRCS) -o $@ $(RAM_LDFLAGS)

build/fw_ram_sched.bin: build/fw_ram_sched.elf
	$(OBJCOPY) -O binary $< $@

build/fw_flash.elf: $(FLASH_SRCS) boot/flash.ld | build
	$(CC) $(FLASH_CFLAGS) -DFLASH_BUILD -DENABLE_SCHEDULER -T boot/flash.ld $(FLASH_SRCS) -o $@ $(LDFLAGS)

# Retained fallback: pre-scheduler superloop image (same sources, no define).
build/fw_superloop.elf: $(FLASH_SRCS) boot/flash.ld | build
	$(CC) $(CFLAGS) -DNOR_WRITE_ENABLE=$(NOR_WRITE) -DFLASH_BUILD -T boot/flash.ld $(FLASH_SRCS) -o $@ $(LDFLAGS)

build/fw_superloop.bin: build/fw_superloop.elf
	$(OBJCOPY) -O binary $< $@

build/fw_superloop_gfh.bin: build/fw_superloop.bin ../dump.bin boot/mk_gfh.py
	python3 boot/mk_gfh.py ../dump.bin $< $@

build/fw_flash.bin: build/fw_flash.elf
	$(OBJCOPY) -O binary $< $@

build/fw_flash_gfh.bin: build/fw_flash.bin ../dump.bin boot/mk_gfh.py
	python3 boot/mk_gfh.py ../dump.bin $< $@

build/fw_dump.elf: $(DUMP_SRCS) boot/flash.ld | build
	$(CC) $(FLASH_CFLAGS) -DFLASH_BUILD -DDUMP_BUILD -T boot/flash.ld $(DUMP_SRCS) -o $@ $(LDFLAGS)

build/fw_dump.bin: build/fw_dump.elf
	$(OBJCOPY) -O binary $< $@

build/fw_dump_gfh.bin: build/fw_dump.bin ../dump.bin boot/mk_gfh.py
	python3 boot/mk_gfh.py ../dump.bin $< $@

clean:
	rm -rf build
