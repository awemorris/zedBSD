# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

DISK_IMAGE_ARTIFACT := $(BUILD)/hdd-image.img

HOST_CC ?= cc
IMAGE_HOST ?= $(BUILD)/zedimage-host

# Host image tool
$(IMAGE_HOST): mk/tools/zedimage-host.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror $< -o $@

# The root holds Chromium (about 350 MiB) and the user's home, whose browser
# profile and cache take some hundred MiB more: 1 GiB left too little room.
# 4 GiB fits an 8 GB card; the inodes are the image tool's most (512 groups
# of 256), for the many small files of a browser cache.
ROOT_MIB ?= 4096
ROOT_INODES ?= 131072

ROOT_IMAGE := $(BUILD)/ufs-root.img
$(ROOT_IMAGE): $(BUILD)/rootfs/.stamp $(IMAGE_PACKAGES_STAMP) $(IMAGE_HOST)
	@mkdir -p $(dir $@)
	$(PYTHON) mk/tools/make-rootfs.py --backend $(abspath $(IMAGE_HOST)) --force --profile aarch64 --output $@ --tree $(BUILD)/rootfs --size-mib $(ROOT_MIB) --min-inodes $(ROOT_INODES)

SWAP_MIB ?= 64
SWAP_IMAGE := $(BUILD)/swap.img
$(SWAP_IMAGE): mk/tools/make-swapfile.py
	@mkdir -p $(dir $@)
	$(PYTHON) mk/tools/make-swapfile.py --size-mib $(SWAP_MIB) --output $@

$(DISK_IMAGE_ARTIFACT): $(BUILD)/vmunix $(ROOT_IMAGE) \
		$(SWAP_IMAGE) $(BUILD)/config.txt $(BUILD)/cmdline.txt \
		$(RPI5_BOOT_FIRMWARE_CACHE_FILES) \
		mk/tools/make-rpi4-ufs-root-hdd-image.py \
		mk/tools/make-rpi4-hdd-image.py \
		mk/tools/check-rpi4-hdd-image.py
	$(PYTHON) mk/tools/make-rpi4-ufs-root-hdd-image.py --force --kernel $(BUILD)/vmunix --ufs-root $(ROOT_IMAGE) --swap-image $(SWAP_IMAGE) --config $(BUILD)/config.txt --cmdline $(BUILD)/cmdline.txt --board rpi5 --firmware-dir $(RPI5_BOOT_FIRMWARE_DIR) $@

.PHONY: disk-image check-disk-image image-rpi5 image-platform

disk-image: $(DISK_IMAGE_ARTIFACT)
image-platform: rootfs-platform $(DISK_IMAGE_ARTIFACT)
image-rpi5: image-platform

check-disk-image: $(DISK_IMAGE_ARTIFACT)
	$(PYTHON) mk/tools/check-rpi4-hdd-image.py --kernel $(BUILD)/vmunix --ufs-root $(ROOT_IMAGE) --swap-image $(SWAP_IMAGE) --config $(BUILD)/config.txt --cmdline $(BUILD)/cmdline.txt --board rpi5 $<
