# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# The desktop's bundled wallpapers.  Every picture is a file of this directory and the build installs it as it is,
# running no python for it.  Aurora, Dawn, Lagoon, Meadow, Tokyo and Twilight are drawn on the host by generate.py
# (Tokyo takes its skyline from Tokyo-skyline.png, which is not installed).  Never edit those six by hand:
#   make -C userland/desktop/wallpapers wallpapers-regenerate    draws them again and writes them here;
#   make -C userland/desktop/wallpapers wallpapers-check         fails unless they are what generate.py draws.
# The check compares bytes, so it also depends on the zlib of the host's python.

WALLPAPERS_DIR := $(dir $(lastword $(MAKEFILE_LIST)))
REPO_ROOT      ?= $(abspath $(WALLPAPERS_DIR)/../../..)
BUILD          ?= $(REPO_ROOT)/build/$(if $(PLATFORM),$(PLATFORM),x86_64)
PYTHON         ?= /usr/bin/python3

KEILAND_WALLPAPERS          ?= $(if $(filter wayland,$(CONFIG_USERLAND_PROGRAMS)),y,n)
KEILAND_WALLPAPER_DEFAULT   := Tokyo-Morning.jpg
KEILAND_WALLPAPER_GENERATED := Aurora Dawn Lagoon Meadow Tokyo Twilight
KEILAND_WALLPAPER_FILES     := $(addprefix $(WALLPAPERS_DIR),$(addsuffix .png,$(KEILAND_WALLPAPER_GENERATED)))
KEILAND_WALLPAPER_WORK      := $(BUILD)/wallpapers

# The pictures as DESTINATION=SOURCE, and those the image takes: all
# of them, less any the root's extra files (ROOTFS_EXTRA_FILES) name.
# The default is also wallpaper.png, whatever its format: the readers go by the contents, not the ending.
# Tokyo-Dawn.jpg, Tokyo-Morning.jpg, Tokyo-Night.jpg: Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
KEILAND_WALLPAPER_DATA := \
	/usr/share/keiland/wallpaper.png=$(WALLPAPERS_DIR)$(KEILAND_WALLPAPER_DEFAULT) \
	/usr/share/keiland/wallpapers/Birch-Lake.png=$(WALLPAPERS_DIR)Birch-Lake.png \
	/usr/share/keiland/wallpapers/Lakeside.png=$(WALLPAPERS_DIR)Lakeside.png \
	/usr/share/keiland/wallpapers/Tokyo-Dawn.jpg=$(WALLPAPERS_DIR)Tokyo-Dawn.jpg \
	/usr/share/keiland/wallpapers/Tokyo-Morning.jpg=$(WALLPAPERS_DIR)Tokyo-Morning.jpg \
	/usr/share/keiland/wallpapers/Tokyo-Night.jpg=$(WALLPAPERS_DIR)Tokyo-Night.jpg \
	$(foreach name,$(KEILAND_WALLPAPER_GENERATED),/usr/share/keiland/wallpapers/$(name).png=$(WALLPAPERS_DIR)$(name).png)

KEILAND_WALLPAPER_TAKEN := \
	$(if $(filter y,$(KEILAND_WALLPAPERS)), \
		$(foreach item,$(KEILAND_WALLPAPER_DATA),\
			$(if $(findstring $(firstword $(subst =, ,$(item)))=,$(ROOTFS_EXTRA_FILES)), \
				,$(item) \
			) \
		) \
	)

PACKAGE_INPUTS += \
	$(foreach item,$(KEILAND_WALLPAPER_TAKEN), \
		$(lastword $(subst =, ,$(item))))

PACKAGE_FILES += \
	$(foreach item,$(KEILAND_WALLPAPER_TAKEN), \
		--file $(item) --mode $(firstword $(subst =, ,$(item)))=0644)

# The package's own make, which runs in this directory (the root's rules
# include this file from the top of the tree).
ifeq ($(CURDIR),$(abspath $(WALLPAPERS_DIR)))
.PHONY: all build
all: build
build: $(KEILAND_WALLPAPER_FILES)
# The root's own lists (PACKAGE_FILES above) name the pictures, so the
# package's record of the files it puts in the root is empty.  Its record of
# the files it read, by which the top-level build knows it was made, names
# this file.
	@mkdir -p $(BUILD)/packages/wallpapers
	@: > $(BUILD)/packages/wallpapers/root-files
	@echo userland/desktop/wallpapers/Makefile > $(BUILD)/packages/wallpapers/inputs
endif

# ---------------------------------------------------------------- the pictures, on the host

# The pictures drawn again, in the work directory.
.PHONY: wallpapers-generate
wallpapers-generate:
	@mkdir -p '$(KEILAND_WALLPAPER_WORK)'
	$(PYTHON) -I '$(WALLPAPERS_DIR)generate.py' '$(KEILAND_WALLPAPER_WORK)' >/dev/null

# The pictures drawn again replace the ones kept here.
.PHONY: wallpapers-regenerate
wallpapers-regenerate: wallpapers-generate
	$(foreach name,$(KEILAND_WALLPAPER_GENERATED),cp '$(KEILAND_WALLPAPER_WORK)/$(name).png' '$(WALLPAPERS_DIR)$(name).png' &&) true

# The pictures drawn again must be the ones kept here, byte for byte.
.PHONY: wallpapers-check
wallpapers-check: wallpapers-generate
	$(foreach name,$(KEILAND_WALLPAPER_GENERATED),cmp '$(KEILAND_WALLPAPER_WORK)/$(name).png' '$(WALLPAPERS_DIR)$(name).png' &&) true
