# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# x86_64 disk image build rules
#

PLATFORM_X86_64_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
REPO_ROOT ?= $(abspath $(PLATFORM_X86_64_DIR)/../..)

DISK_IMAGE_ARTIFACT := $(BUILD)/hdd-image.img

HOST_CC ?= cc
IMAGE_HOST ?= $(BUILD)/zedimage-host

# Host image tool
$(IMAGE_HOST): mk/tools/zedimage-host.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror $< -o $@

# Variant: bios, uefi (alias: native), hybrid
ifeq ($(strip $(VARIANT)),)
VARIANT := $(if $(ZEDBSD_VARIANT),$(ZEDBSD_VARIANT),uefi)
endif

VARIANT_STAMP := $(BUILD)/.variant-$(VARIANT)
$(VARIANT_STAMP):
	@mkdir -p $(dir $@)
	@rm -f $(BUILD)/.variant-*
	@touch $@

# Where the loader takes the kernel from.  The UEFI image's loader reads the
# root's /boot/vmunix (kernel=rootpart:), as on a system the installer
# installed, so that a kernel sysinst puts on the stick is the one started;
# it finds the root only by its PARTUUID (rootpart=PARTUUID=), which the
# image's table gives the root partition.  The BIOS loaders read no UFS, so
# the bios and hybrid images start the BOOT FAT's vmunix.  The FAT keeps its
# vmunix in every variant, and kernel=vmunix in zedbsd.cfg starts it.
ifeq ($(filter-out uefi native,$(VARIANT)),)
KERNEL_ON_ROOT := y
else
KERNEL_ON_ROOT := n
endif

# The root partition's PARTUUID, chosen once for the build directory.
ROOT_PARTUUID_FILE := $(BUILD)/root-partuuid
$(ROOT_PARTUUID_FILE):
	@mkdir -p $(dir $@)
	$(PYTHON) -c 'import uuid; print(uuid.uuid4())' > $@.tmp
	mv -f $@.tmp $@

# The bios image's disk signature, chosen once for the build directory.  Its
# MBR names no partition by a label, so zedbsd.cfg names the root and the swap
# by the signature and the partition's number (PARTUUID=ssssssss-nn).
DISK_SIGNATURE_FILE := $(BUILD)/disk-signature
$(DISK_SIGNATURE_FILE):
	@mkdir -p $(dir $@)
	$(PYTHON) -c 'import secrets; print("%08x" % (secrets.randbelow(0xffffffff) + 1))' > $@.tmp
	mv -f $@.tmp $@

# The kernel in the root's tree, at /boot/vmunix with the mode sysinst gives
# it, in every variant.  It is put in after the tree is made, as the image's
# packages are, and the tree is made again from nothing when it changes.
ROOT_KERNEL := $(BUILD)/rootfs/boot/vmunix
$(ROOT_KERNEL): $(BUILD)/vmunix $(BUILD)/rootfs/.stamp
	cp -f $< $(BUILD)/root-kernel.tmp
	chmod 0644 $(BUILD)/root-kernel.tmp
	mv -f $(BUILD)/root-kernel.tmp $@

SWAP_MIB ?= 1024
BOOT_MIB ?= 256
ROOT_MIB ?= 4096
ROOT_INODES ?= 65536

SWAP_IMAGE := $(BUILD)/native-swap-$(SWAP_MIB)m.img
$(SWAP_IMAGE): mk/tools/make-swapfile.py
	@mkdir -p $(dir $@)
	$(PYTHON) mk/tools/make-swapfile.py --size-mib $(SWAP_MIB) --label zedBSD-swap --output $@

ZEDBSD_CONFIG_SRC := mk/platform-x86_64/zedbsd.cfg

# CONFIG_BOOT_SPLASH: an image that starts by UEFI keeps the firmware's logo
# on the screen (logo=firmware) under a quiet boot's turning dots.  The
# loader shows no first screen, which would draw over it, and does not stop to
# wait for a key (menu.wait=0); Control-C typed while it ran still opens the
# loader's command line.
FIRMWARE_LOGO := $(if $(filter uefi native hybrid,$(VARIANT)),$(filter y,$(CONFIG_BOOT_SPLASH)))

BOOT_CONFIG_STAMP := $(BUILD)/.boot-config-$(VARIANT)-splash_$(CONFIG_BOOT_SPLASH)-login_$(CONFIG_GRAPHICAL_LOGIN)-quiet_$(CONFIG_QUIET_BOOT)
$(BOOT_CONFIG_STAMP):
	@mkdir -p $(dir $@)
	@rm -f $(BUILD)/.boot-config-*
	@touch $@

ZEDBSD_CONFIG := $(BUILD)/zedbsd.cfg
$(ZEDBSD_CONFIG): $(ZEDBSD_CONFIG_SRC) $(VARIANT_STAMP) $(BOOT_CONFIG_STAMP) $(PLATFORM_X86_64_DIR)/image.mk \
		$(if $(filter y,$(KERNEL_ON_ROOT)),$(ROOT_PARTUUID_FILE)) \
		$(if $(filter bios,$(VARIANT)),$(DISK_SIGNATURE_FILE))
	@mkdir -p $(dir $@)
	cp $< $@.tmp
	$(if $(filter y,$(KERNEL_ON_ROOT)),sed -e 's|^kernel=.*|kernel=rootpart:/boot/vmunix|' \
		-e "s|^rootpart=.*|rootpart=PARTUUID=$$(cat $(ROOT_PARTUUID_FILE))|" $@.tmp > $@.edit && mv -f $@.edit $@.tmp)
	$(if $(filter bios,$(VARIANT)),sed -e "s|^rootpart=.*|rootpart=PARTUUID=$$(cat $(DISK_SIGNATURE_FILE))-02|" \
		-e "s|^swap0=.*|swap0=PARTUUID=$$(cat $(DISK_SIGNATURE_FILE))-03|" $@.tmp > $@.edit && mv -f $@.edit $@.tmp)
	$(if $(filter y,$(CONFIG_GRAPHICAL_LOGIN)),printf '%s\n' login=graphical >> $@.tmp)
	$(if $(filter y,$(CONFIG_QUIET_BOOT) $(FIRMWARE_LOGO)),printf '%s\n' kmsg=quiet >> $@.tmp)
	$(if $(FIRMWARE_LOGO),printf '%s\n' logo=firmware >> $@.tmp)
	$(if $(FIRMWARE_LOGO),printf '%s\n' menu.wait=0 >> $@.tmp)
	mv -f $@.tmp $@

ROOT_IMAGE := $(BUILD)/x86_64-native-root-$(ROOT_MIB)m.ufs
$(ROOT_IMAGE): $(BUILD)/rootfs/.stamp $(IMAGE_PACKAGES_STAMP) $(ROOT_KERNEL) $(IMAGE_HOST)
	@mkdir -p $(dir $@)
	$(PYTHON) mk/tools/make-rootfs.py --backend $(abspath $(IMAGE_HOST)) --force --profile amd64 --output $@ --tree $(BUILD)/rootfs --size-mib $(ROOT_MIB) --min-inodes $(ROOT_INODES)

COMMON_DEPS := $(BUILD)/vmunix $(ROOT_IMAGE) $(SWAP_IMAGE) $(ZEDBSD_CONFIG) \
		$(if $(filter y,$(KERNEL_ON_ROOT)),$(ROOT_PARTUUID_FILE))

ifeq ($(filter-out uefi native,$(VARIANT)),)
VARIANT_DEPS := $(BUILD)/uefi/BOOTX64.EFI
else ifeq ($(VARIANT),bios)
VARIANT_DEPS := $(BUILD)/bootloader/stage1-native.bin \
		$(BUILD)/bootloader/stage2-chain.bin \
		$(BUILD)/bootloader/partition-pbr.bin \
		$(BUILD)/bootloader/BOOTZBSD.EXE
else ifeq ($(VARIANT),hybrid)
VARIANT_DEPS := $(BUILD)/uefi/BOOTX64.EFI \
		$(BUILD)/bootloader/stage1.bin \
		$(BUILD)/bootloader/stage2-chain.bin \
		$(BUILD)/bootloader/partition-pbr.bin \
		$(BUILD)/bootloader/BOOTZBSD.EXE
endif

$(DISK_IMAGE_ARTIFACT): $(COMMON_DEPS) $(VARIANT_DEPS) $(VARIANT_STAMP) $(BOOT_CONFIG_STAMP) mk/tools/make-x86-hdd-image.py
	$(PYTHON) mk/tools/make-x86-hdd-image.py --force --variant $(if $(filter native,$(VARIANT)),uefi,$(VARIANT)) --kernel $(BUILD)/vmunix --zedbsd-config $(ZEDBSD_CONFIG) $(if $(filter y,$(KERNEL_ON_ROOT)),--root-partuuid $$(cat $(ROOT_PARTUUID_FILE))) $(if $(filter bios,$(VARIANT)),--disk-signature $$(cat $(DISK_SIGNATURE_FILE))) --ufs-root $(ROOT_IMAGE) --swap-image $(SWAP_IMAGE) $(if $(filter uefi native hybrid,$(VARIANT)),--bootx64 $(BUILD)/uefi/BOOTX64.EFI) $(if $(filter bios,$(VARIANT)),--stage1 $(BUILD)/bootloader/stage1-native.bin) $(if $(filter hybrid,$(VARIANT)),--stage1 $(BUILD)/bootloader/stage1.bin) $(if $(filter bios hybrid,$(VARIANT)),--stage2 $(BUILD)/bootloader/stage2-chain.bin) $(if $(filter bios hybrid,$(VARIANT)),--partition-pbr $(BUILD)/bootloader/partition-pbr.bin) $(if $(filter bios hybrid,$(VARIANT)),--bootzbsd $(BUILD)/bootloader/BOOTZBSD.EXE) --fat-size-mib $(BOOT_MIB) $@

.PHONY: image-platform check-disk-image
image-platform: rootfs-platform $(DISK_IMAGE_ARTIFACT)

.PHONY: check-disk-image
check-disk-image: $(DISK_IMAGE_ARTIFACT)
	$(PYTHON) mk/tools/check-x86-hdd-image.py --variant $(if $(filter native,$(VARIANT)),uefi,$(VARIANT)) --kernel $(BUILD)/vmunix --zedbsd-config $(ZEDBSD_CONFIG) --ufs-root $(ROOT_IMAGE) --swap-image $(SWAP_IMAGE) $(if $(filter uefi native hybrid,$(VARIANT)),--bootx64 $(BUILD)/uefi/BOOTX64.EFI) $(if $(filter bios,$(VARIANT)),--stage1 $(BUILD)/bootloader/stage1-native.bin) $(if $(filter hybrid,$(VARIANT)),--stage1 $(BUILD)/bootloader/stage1.bin) $(if $(filter bios hybrid,$(VARIANT)),--stage2 $(BUILD)/bootloader/stage2-chain.bin) $(if $(filter bios hybrid,$(VARIANT)),--partition-pbr $(BUILD)/bootloader/partition-pbr.bin) $(if $(filter bios hybrid,$(VARIANT)),--bootzbsd $(BUILD)/bootloader/BOOTZBSD.EXE) $<
