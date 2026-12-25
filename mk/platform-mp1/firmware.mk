# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Moonphaser SoC v1 device tree
#
# The card carries the board's device tree, mp1.dtb.  It is built from
# mp1.dts, which holds the places the boot loader writes into at boot time,
# so none of the build's settings goes into it.
#

DTC ?= dtc

# dtc warns that bootargs is not a string: it is the room of zeros the loader
# writes the command line into.
$(BUILD)/mp1.dtb: mk/platform-mp1/mp1.dts
	@command -v $(DTC) >/dev/null 2>&1 || { echo 'mp1: dtc (the device tree compiler) is needed to build the device tree' >&2; exit 1; }
	@mkdir -p $(dir $@)
	$(TARGET_CLANG) -E -undef -x assembler-with-cpp -P $< -o $(BUILD)/mp1.pp.dts
	$(DTC) -W no-chosen_node_bootargs -I dts -O dtb -o $@.tmp $(BUILD)/mp1.pp.dts
	@mv -f $@.tmp $@

# Nothing is fetched for this board.
.PHONY: download
download:

.PHONY: firmware-platform
firmware-platform: $(BUILD)/mp1.dtb

.PHONY: firmware-licenses-platform
firmware-licenses-platform:
	$(MAKE) -f mk/userland.mk firmware-licenses PLATFORM=$(PLATFORM) BUILD=$(BUILD) ZEDBSD_CONFIGMK=$(ZEDBSD_CONFIGMK) TOPLEVEL_BUILD=$(TOPLEVEL_BUILD)
