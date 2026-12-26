# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Moonphaser SoC v1 (riscv64) SD card image build rules
#
# The card has a GPT: the boot ROM's header and the two loader stages between
# its table and block 2048, a FAT32 partition with the firmware, the device
# tree, the kernel, zedbsd.cfg and the initial ramdisk, the UFS root and the
# swap, and the backup table at the end.  Another computer can replace the
# files of the FAT32 partition.
#

DISK_IMAGE_ARTIFACT := $(BUILD)/hdd-image.img

HOST_CC ?= cc
IMAGE_HOST ?= $(BUILD)/zedimage-host

# Host image tool
$(IMAGE_HOST): mk/tools/zedimage-host.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror $< -o $@

# The boot partition's size; FAT32 with the loader's cluster count needs 129.
MP1_BOOT_MIB ?= 256

# The roots' sizes and inodes, and the swap's size (0 makes no swap).
ROOT_MIB ?= 256
ROOT_INODES ?= 16384
RAMDISK_ROOT_INODES ?= 1024
SWAP_MIB ?= 64

# The tree and the image of the ramdisk; lumiere-gpu's mp1-card.py
# (MP1_CARD_TOOL) writes and checks the card.
MP1_IMAGE_TOOL := mk/platform-mp1/tools/make-mp1-image.py

# The files that follow the configuration are written every time and replaced
# only when their contents change.
.PHONY: FORCE_BOOT_FILES
FORCE_BOOT_FILES:

# The images are made again when one of these values changes.
MP1_IMAGE_CONFIG := $(BUILD)/.mp1-image-config
$(MP1_IMAGE_CONFIG): FORCE_BOOT_FILES
	@mkdir -p $(dir $@)
	@printf '%s\n' 'MP1_BOOT_MIB=$(MP1_BOOT_MIB)' 'RAMDISK_ROOT_MIB=$(RAMDISK_ROOT_MIB)' \
		'ROOT_MIB=$(ROOT_MIB)' 'ROOT_INODES=$(ROOT_INODES)' 'RAMDISK_ROOT_INODES=$(RAMDISK_ROOT_INODES)' \
		'SWAP_MIB=$(SWAP_MIB)' 'MP1_RAMDISK_LIST=$(MP1_RAMDISK_LIST)' 'MP1_FIRMWARE=$(MP1_FIRMWARE)' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

# zedbsd.cfg names the kernel and then one parameter a line.
$(BUILD)/zedbsd.cfg: FORCE_BOOT_FILES
	@mkdir -p $(dir $@)
	$(foreach word,$(MP1_BOOTARGS),$(if $(filter =% %=,$(word))$(if $(findstring =,$(word)),,y),$(error mp1: MP1_BOOTARGS: $(word) is not name=value)))
	$(foreach word,$(MP1_BOOTARGS),$(if $(findstring ',$(word)),$(error mp1: MP1_BOOTARGS: $(word) has a quote)))
	@printf '%s\n' 'kernel=vmunix' $(foreach word,$(MP1_BOOTARGS),'$(word)') > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

MP1_ROOT_IMAGE := $(BUILD)/ufs-root.img
$(MP1_ROOT_IMAGE): $(BUILD)/rootfs/.stamp $(IMAGE_PACKAGES_STAMP) $(IMAGE_HOST) $(MP1_IMAGE_CONFIG)
	@mkdir -p $(dir $@)
	$(PYTHON) mk/tools/make-rootfs.py \
		--backend $(abspath $(IMAGE_HOST)) --force \
		--profile riscv64 --output $@ --tree $(BUILD)/rootfs \
		--size-mib $(ROOT_MIB) --min-inodes $(ROOT_INODES)

# The small root of the initial ramdisk takes the listed files of the full one.
$(BUILD)/ramdisk-root.stamp: $(BUILD)/rootfs/.stamp $(IMAGE_PACKAGES_STAMP) $(MP1_RAMDISK_LIST) \
		$(MP1_IMAGE_TOOL) $(MP1_IMAGE_CONFIG)
	rm -rf $(BUILD)/ramdisk-root
	$(PYTHON) $(MP1_IMAGE_TOOL) tree --from $(BUILD)/rootfs --list $(MP1_RAMDISK_LIST) $(BUILD)/ramdisk-root
	@touch $@

$(BUILD)/ufs-ramdisk-root.img: $(BUILD)/ramdisk-root.stamp $(IMAGE_HOST) $(MP1_IMAGE_CONFIG)
	$(PYTHON) mk/tools/make-rootfs.py \
		--backend $(abspath $(IMAGE_HOST)) --force \
		--profile riscv64 --output $@ --tree $(BUILD)/ramdisk-root \
		--size-mib $(RAMDISK_ROOT_MIB) --min-inodes $(RAMDISK_ROOT_INODES)

$(BUILD)/ramdisk.img: $(BUILD)/ufs-ramdisk-root.img $(MP1_IMAGE_TOOL) $(MP1_IMAGE_CONFIG)
	$(PYTHON) $(MP1_IMAGE_TOOL) ramdisk --root $< --size-mib $(MP1_RAMDISK_MIB) $@

# RAMDISK_ROOT_MIB=0 leaves the ramdisk out, and SWAP_MIB=0 the swap.
MP1_RAMDISK := $(if $(filter 0,$(RAMDISK_ROOT_MIB)),,$(BUILD)/ramdisk.img)
MP1_SWAP := $(if $(filter 0,$(SWAP_MIB)),,$(BUILD)/swap.img)

$(BUILD)/swap.img: mk/tools/make-swapfile.py $(MP1_IMAGE_CONFIG)
	@mkdir -p $(dir $@)
	$(PYTHON) mk/tools/make-swapfile.py \
		--size-mib $(SWAP_MIB) --output $@

# The partitions after the boot partition, as name, GPT type and file.
MP1_ROOT_PARTITION = zedBSD-root-sd,516e7cb6-6ecf-11d6-8ff8-00022d09712b,$(MP1_ROOT_IMAGE)
MP1_SWAP_PARTITION = zedBSD-swap,516e7cb5-6ecf-11d6-8ff8-00022d09712b,$(MP1_SWAP)

MP1_CARD_ARGS = \
	--stage1 $(MP1_LOADER_DIR)/stage1.bin \
	--stage2 $(MP1_LOADER_DIR)/stage2.bin \
	--sbi $(MP1_FIRMWARE) \
	--dtb $(BUILD)/mp1.dtb \
	--kernel $(BUILD)/vmunix \
	--config $(BUILD)/zedbsd.cfg \
	$(if $(MP1_RAMDISK),--ramdisk $(MP1_RAMDISK)) \
	--partition $(MP1_ROOT_PARTITION) \
	$(if $(MP1_SWAP),--partition $(MP1_SWAP_PARTITION)) \
	--volume-label ZEDBSD \
	--boot-mib $(MP1_BOOT_MIB)

$(DISK_IMAGE_ARTIFACT): $(MP1_LOADER_DIR)/stage1.bin $(MP1_LOADER_DIR)/stage2.bin $(MP1_FIRMWARE) \
		$(BUILD)/mp1.dtb $(BUILD)/vmunix $(BUILD)/zedbsd.cfg $(MP1_RAMDISK) $(MP1_ROOT_IMAGE) $(MP1_SWAP) \
		$(MP1_CARD_TOOL) $(MP1_STAGE_TOOL) $(MP1_LUMIERE_STAMP) $(MP1_IMAGE_CONFIG)
	$(PYTHON) $(MP1_CARD_TOOL) disk $(MP1_CARD_ARGS) $@

.PHONY: disk-image check-disk-image image-platform ramdisk-image

disk-image: $(DISK_IMAGE_ARTIFACT)
image-platform: rootfs-platform $(DISK_IMAGE_ARTIFACT)

# The ramdisk alone, which needs neither the firmware nor the loader.
ramdisk-image: $(MP1_RAMDISK)

check-disk-image: $(DISK_IMAGE_ARTIFACT)
	$(PYTHON) $(MP1_CARD_TOOL) check $(MP1_CARD_ARGS) $<
