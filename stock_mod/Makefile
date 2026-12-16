# Tier-3 stock MMI patcher targets. Host-only (no device needed to build/verify).
DUMP ?= ../dump.bin
SLOT := build/slot_null_mmi.bin

.PHONY: patch verify clean

patch: $(SLOT)

$(SLOT): tools/patch_tier3.py payload/probe1_null_mmi.S $(DUMP) | build
	python3 tools/patch_tier3.py --dump $(DUMP) --out $(SLOT)

verify: $(SLOT)
	python3 tools/patch_tier3.py --dump $(DUMP) --mode verify --slot $(SLOT)

build:
	mkdir -p build

clean:
	rm -rf build
