# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Moonphaser SoC v1 boot loader and SBI firmware source
#
# The boot loader, the SBI firmware, the board's device tree source and the
# tools that write and check the card are part of moonphaser-soc (fw/mp1-*).  A
# build takes the files moonphaser-soc.sha256 lists from one commit of it,
# checks every SHA-256, and keeps them in a cache; after that no network is
# needed.
# Every build that uses them checks the cache's contents again, and takes a
# file that is missing or differs anew.
#
# MP1_SOC_TREE names a checkout or a copy of moonphaser-soc to take them from
# instead of GitHub; they are checked the same way, and a git work tree that
# has the commit gives the commit's files, whatever it has checked out.
# MP1_SOC_UNVERIFIED=y builds from that tree as it is, without a check or
# the cache, for work on the loader.
#

override MP1_SOC_REVISION := eb675740289945e7604b6f4bc069191c175e9616

override MP1_SOC_URL := https://raw.githubusercontent.com/awemorris/moonphaser-soc/$(MP1_SOC_REVISION)

override MP1_SOC_LIST := mk/platform-mp1/moonphaser-soc.sha256

override MP1_SOC_FILES := $(shell awk '{print $$2}' $(MP1_SOC_LIST))

MP1_SOC_CACHE_ROOT ?= build/sources/firmware/moonphaser-soc
MP1_SOC_TREE ?=
MP1_SOC_UNVERIFIED ?=

# The files of the source are named by their paths, so the cache's directory is
# one word with no blank at either end: the letters around it keep those blanks.
ifneq ($(words x$(MP1_SOC_CACHE_ROOT)x)$(words $(MP1_SOC_CACHE_ROOT)),11)
$(error mp1: MP1_SOC_CACHE_ROOT must be one path without spaces, not "$(MP1_SOC_CACHE_ROOT)"; give such a directory, or leave it out)
endif

# The source is read from the tree itself when it is not verified, and from the
# cache of the commit otherwise.
ifneq ($(MP1_SOC_UNVERIFIED),)

# Only y asks for a build without the check.
ifneq ($(MP1_SOC_UNVERIFIED),y)
$(error mp1: MP1_SOC_UNVERIFIED is y or empty)
endif

# Such a build reads a tree, which has to be named.
ifeq ($(MP1_SOC_TREE),)
$(error mp1: MP1_SOC_UNVERIFIED=y needs MP1_SOC_TREE)
endif

# Its files are named by their paths as well.
ifneq ($(words x$(MP1_SOC_TREE)x),1)
$(error mp1: with MP1_SOC_UNVERIFIED=y, MP1_SOC_TREE must be one path without spaces, not "$(MP1_SOC_TREE)"; reach the tree by such a path, for example through a symbolic link)
endif

override MP1_SOC_DIR := $(abspath $(MP1_SOC_TREE))
else
override MP1_SOC_DIR := $(MP1_SOC_CACHE_ROOT)/$(MP1_SOC_REVISION)
endif

override MP1_SOC_PATHS := $(addprefix $(MP1_SOC_DIR)/,$(MP1_SOC_FILES))

override MP1_DTS := $(MP1_SOC_DIR)/fw/mp1-bootloader/dts/mp1.dts
override MP1_STAGE_TOOL := $(MP1_SOC_DIR)/fw/mp1-bootloader/tools/mp1-stage.py
override MP1_CARD_TOOL := $(MP1_SOC_DIR)/fw/mp1-bootloader/tools/mp1-card.py

# What is built from the source follows where it is taken from: the record is
# written every time and replaced only when the directory changes.
override MP1_SOC_STAMP := $(BUILD)/.mp1-soc-source

.PHONY: FORCE_MP1_SOC_SOURCE
FORCE_MP1_SOC_SOURCE:
$(MP1_SOC_STAMP): FORCE_MP1_SOC_SOURCE
# A tree that is built from without the check is looked for and announced.
ifeq ($(MP1_SOC_UNVERIFIED),y)
	@test -d '$(MP1_SOC_TREE)/fw/mp1-bootloader' || { echo "mp1: MP1_SOC_TREE=$(MP1_SOC_TREE) has no fw/mp1-bootloader. Give a checkout of moonphaser-soc, or leave MP1_SOC_TREE out to fetch commit $(MP1_SOC_REVISION)." >&2; exit 1; }
	@echo 'mp1: building moonphaser-soc from $(MP1_SOC_TREE), not verified'
endif
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(MP1_SOC_DIR)' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

# The files are used as the tree has them, or from the cache once it is checked.
ifeq ($(MP1_SOC_UNVERIFIED),y)
$(MP1_SOC_PATHS): | $(MP1_SOC_STAMP) ;
else
$(MP1_SOC_PATHS): | $(MP1_SOC_DIR)/.verified ;

# Every build that uses the source checks the cache by its contents, not its
# times.  A cache that holds the listed contents is left as it is, so nothing is
# built again.  Otherwise the files are gathered in a temporary directory, and
# only when every one of them has its SHA-256, those that differ enter the cache.
$(MP1_SOC_DIR)/.verified: FORCE_MP1_SOC_SOURCE
	@mkdir -p $(dir $@)
	@set -eu; \
	if (cd '$(MP1_SOC_DIR)' && LC_ALL=C sha256sum -c --quiet '$(abspath $(MP1_SOC_LIST))') >/dev/null 2>&1; then \
		test -f '$@' || touch '$@'; \
		exit 0; \
	fi; \
	tmp='$(MP1_SOC_DIR)'.tmp.$$$$; \
	tree='$(MP1_SOC_TREE)'; \
	trap 'rm -rf "$$tmp"' EXIT; \
	trap 'exit 1' HUP INT TERM; \
	for file in $(MP1_SOC_FILES); do mkdir -p "$$tmp/$$(dirname "$$file")"; done; \
	if test -z "$$tree"; then \
		for file in $(MP1_SOC_FILES); do \
			printf 'url = "%s/%s"\noutput = "%s/%s"\n' '$(MP1_SOC_URL)' "$$file" "$$tmp" "$$file"; \
		done | curl --fail --fail-early --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5 --create-dirs -K - || \
			{ echo "mp1: cannot fetch the boot loader's source (moonphaser-soc $(MP1_SOC_REVISION)). Run \"make PLATFORM=mp1 firmware\" once with a network, or give MP1_SOC_TREE=/path/to/moonphaser-soc, a clone that has this commit." >&2; exit 1; }; \
	elif prefix=$$(git -C "$$tree" rev-parse --show-prefix 2>/dev/null) && test -z "$$prefix" && \
			git -C "$$tree" cat-file -e '$(MP1_SOC_REVISION)^{commit}' 2>/dev/null; then \
		for file in $(MP1_SOC_FILES); do \
			git -C "$$tree" show "$(MP1_SOC_REVISION):$$file" > "$$tmp/$$file" 2>/dev/null || :; \
		done; \
	else \
		test -d "$$tree/fw/mp1-bootloader" || \
			{ echo "mp1: MP1_SOC_TREE=$$tree has no fw/mp1-bootloader. Give a checkout of moonphaser-soc, or leave MP1_SOC_TREE out to fetch commit $(MP1_SOC_REVISION)." >&2; exit 1; }; \
		for file in $(MP1_SOC_FILES); do \
			if test -f "$$tree/$$file"; then cp "$$tree/$$file" "$$tmp/$$file"; fi; \
		done; \
	fi; \
	if ! report=$$(cd "$$tmp" && LC_ALL=C sha256sum -c --quiet '$(abspath $(MP1_SOC_LIST))' 2>/dev/null); then \
		file=$$(printf '%s\n' "$$report" | sed -n 's/: FAILED.*//p' | head -n 1); \
		echo "mp1: $$file is not the one of moonphaser-soc $(MP1_SOC_REVISION). Fetch it with \"make PLATFORM=mp1 firmware\" and a network, or give an MP1_SOC_TREE that has this commit." >&2; \
		exit 1; \
	fi; \
	for file in $(MP1_SOC_FILES); do \
		if ! cmp -s "$$tmp/$$file" '$(MP1_SOC_DIR)'/"$$file"; then \
			mkdir -p '$(MP1_SOC_DIR)'/"$$(dirname "$$file")"; \
			mv -f "$$tmp/$$file" '$(MP1_SOC_DIR)'/"$$file"; \
		fi; \
	done; \
	touch '$@'
endif

.PHONY: download mp1-soc-source
download: mp1-soc-source
mp1-soc-source: $(MP1_SOC_PATHS)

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
$(BUILD)/mp1.dtb: $(MP1_DTS) $(MP1_SOC_STAMP)
	@command -v $(DTC) >/dev/null 2>&1 || { echo 'mp1: dtc (the device tree compiler) is needed to build the device tree' >&2; exit 1; }
	@mkdir -p $(dir $@)
	$(TARGET_CLANG) -E -undef -x assembler-with-cpp -P $< -o $(BUILD)/mp1.pp.dts
	$(DTC) -W no-chosen_node_bootargs -I dts -O dtb -o $@.tmp $(BUILD)/mp1.pp.dts
	@mv -f $@.tmp $@

.PHONY: firmware-platform
firmware-platform: mp1-soc-source $(BUILD)/mp1.dtb

.PHONY: firmware-licenses-platform
firmware-licenses-platform:
	$(MAKE) -f mk/userland.mk firmware-licenses PLATFORM=$(PLATFORM) BUILD=$(BUILD) ZEDBSD_CONFIGMK=$(ZEDBSD_CONFIGMK) TOPLEVEL_BUILD=$(TOPLEVEL_BUILD)
