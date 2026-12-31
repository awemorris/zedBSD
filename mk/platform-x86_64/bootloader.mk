# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

ZEDBSD_CONFIG        := mk/platform-x86_64/zedbsd.cfg
NATIVE_ZEDBSD_CONFIG := mk/platform-x86_64/zedbsd-native.cfg
IMAGE_CONTRACT_STAMP := $(BUILD)/.disk-image-contract
IMAGE_STAGE1         := $(if $(filter bios,$(ZEDBSD_VARIANT)), $(BUILD)/bootloader/stage1-native.bin,$(BUILD)/bootloader/stage1.bin)

UEFI_LOADER := bootloader/uefi
BIOS_LOADER := bootloader/pcat

EFI_CC     := $(ZEDBSD_TARGET_LLVM_BIN)/clang --target=x86_64-unknown-windows
EFI_LD     := $(ZEDBSD_TARGET_LLVM_BIN)/lld-link
EFI_NM     := $(ZEDBSD_TARGET_LLVM_BIN)/llvm-nm

EFI_CFLAGS := \
	-std=c11 \
	-ffreestanding \
	-fshort-wchar \
	-mno-red-zone \
	-fno-stack-protector \
	-fno-builtin \
	-fno-asynchronous-unwind-tables \
	-fno-unwind-tables \
	-fno-ident \
	-ffunction-sections \
	-fdata-sections \
	-Os \
	-Wall \
	-Wextra \
	-Werror -I. \
	-MMD \
	-MP \
	-DZEDBSD_VERSION=\"$(VERSION)\"

.PHONY: bootloader-platform
bootloader-platform: $(BUILD)/uefi/BOOTX64.EFI \
                     $(BUILD)/bootloader/stage1.bin \
                     $(BUILD)/bootloader/stage1-native.bin \
                     $(BUILD)/bootloader/stage2-chain.bin \
                     $(BUILD)/bootloader/partition-pbr.bin \
                     $(BUILD)/bootloader/BOOTZBSD.EXE

#
# UEFI bootloader
#
# UEFI_TOOLCHAIN picks the tools that make BOOTX64.EFI: llvm (clang and
# lld-link) or zcc (the zedBSD C compiler, linker and objcopy).  Both write
# $(BUILD)/uefi/BOOTX64.EFI.
#

UEFI_TOOLCHAIN ?= llvm

# Neither the image nor an object names what made it, so a record of the tools
# and the compile command stands between the builds: changing UEFI_TOOLCHAIN,
# VERSION or a flag rewrites the record, and all of them are made again.
UEFI_TOOLCHAIN_STAMP := $(BUILD)/uefi/.toolchain

.PHONY: uefi-toolchain-force
uefi-toolchain-force:

$(UEFI_TOOLCHAIN_STAMP): uefi-toolchain-force
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(UEFI_TOOLCHAIN) $(UEFI_COMPILE)' | cmp -s - $@ || printf '%s\n' '$(UEFI_TOOLCHAIN) $(UEFI_COMPILE)' > $@

# The loader's sources.  mem.c is only in the zcc build: the zedBSD compiler
# calls memcpy and memset for a large structure copy, which the LLVM build
# expands in line.
ZEFI_SOURCES := \
	$(UEFI_LOADER)/bootx64.c \
	$(UEFI_LOADER)/elf64.c \
	$(UEFI_LOADER)/framebuffer.c \
	$(UEFI_LOADER)/video.c \
	$(UEFI_LOADER)/logo.c \
	$(UEFI_LOADER)/boot-keys.c \
	$(UEFI_LOADER)/memory-map.c \
	$(UEFI_LOADER)/memory-map-v6.c \
	$(UEFI_LOADER)/runtime-map.c \
	$(UEFI_LOADER)/runtime-pages.c \
	$(UEFI_LOADER)/volume-discovery.c \
	$(UEFI_LOADER)/zedbsd-config.c \
	$(UEFI_LOADER)/root-config.c \
	$(UEFI_LOADER)/boot-settings.c \
	$(UEFI_LOADER)/root-copy.c \
	$(UEFI_LOADER)/menu-files.c \
	$(UEFI_LOADER)/menu-firmware.c \
	$(UEFI_LOADER)/menu-keys.c \
	$(UEFI_LOADER)/menu-wait.c \
	$(UEFI_LOADER)/menu-save.c \
	$(UEFI_LOADER)/screen.c \
	$(UEFI_LOADER)/text-view.c \
	$(UEFI_LOADER)/menu-run.c \
	$(UEFI_LOADER)/partitions.c \
	$(UEFI_LOADER)/disks.c \
	$(UEFI_LOADER)/disk-model.c \
	$(UEFI_LOADER)/disk-directory.c \
	$(UEFI_LOADER)/boot-entries.c \
	$(UEFI_LOADER)/machine-facts.c \
	$(UEFI_LOADER)/mem.c \
	bootloader/common/logo-path.c \
	bootloader/common/boot-override.c \
	bootloader/common/memory-map.c \
	bootloader/common/ufs-read.c \
	bootloader/common/ok-device.c \
	bootloader/common/ok-forth.c \
	bootloader/common/ok-forth-run.c \
	bootloader/common/ok-line.c \
	bootloader/common/ok-screen.c \
	bootloader/common/ok-list.c \
	bootloader/common/boot-choice.c \
	bootloader/common/boot-config-edit.c \
	bootloader/common/boot-list.c \
	bootloader/common/canvas.c \
	bootloader/common/gallant-font.c \
	bootloader/common/boot-mark.c \
	bootloader/common/text-screen.c \
	bootloader/common/smbios.c \
	bootloader/common/start-screen.c \
	bootloader/common/menu-font.c \
	bootloader/common/menu-font-data.c \
	bootloader/common/boot-menu.c \
	bootloader/common/boot-menu-cli.c \
	bootloader/common/boot-menu-config.c \
	bootloader/common/boot-menu-disks.c \
	bootloader/common/boot-menu-draw.c \
	bootloader/common/boot-menu-edits.c \
	bootloader/common/boot-menu-env.c \
	bootloader/common/boot-menu-options.c \
	bootloader/common/boot-menu-recovery.c

# The rules that make the image with the chosen tools.
ifeq ($(UEFI_TOOLCHAIN),zcc)

ZEFI_DIR     := $(BUILD)/uefi-zcc
ZEFI_OBJECTS := $(patsubst %.c,$(ZEFI_DIR)/%.o,$(ZEFI_SOURCES)) $(ZEFI_DIR)/$(UEFI_LOADER)/transition.o
ZEFI_TARGET  := --target=x86_64-unknown-zedbsd --sysroot=$(SYSROOT)
ZEFI_CFLAGS  := $(ZEFI_TARGET) -nostdinc -Iinclude/libc -Iinclude -I. \
		-std=c11 -fPIE -Os -Wall -Wextra -Werror -MMD -MP \
		-DZEDBSD_VERSION=\"$(VERSION)\"

UEFI_COMPILE := $(ZCC_CC) $(ZEFI_CFLAGS)
UEFI_OBJECTS := $(ZEFI_OBJECTS)

$(BUILD)/uefi/BOOTX64.EFI: $(ZEFI_DIR)/bootx64.elf $(ZCC_OBJCOPY) $(UEFI_TOOLCHAIN_STAMP)
	@mkdir -p $(dir $@)
	$(ZCC_OBJCOPY) -O efi-app-x86_64 $< $@.tmp
	$(PYTHON) mk/tools/check-efi-image.py --elf $< $@.tmp
	@mv -f $@.tmp $@

$(ZEFI_DIR)/bootx64.elf: $(ZEFI_OBJECTS)
	$(ZCC_LD) -pie -e efi_main --gc-sections -o $@ $(ZEFI_OBJECTS)

$(ZEFI_DIR)/%.o: %.c $(ZCC_DIR)/.cc-stamp
	@mkdir -p $(dir $@)
	$(ZCC_CC) $(ZEFI_CFLAGS) -c $< -o $@

$(ZEFI_DIR)/%.o: %.S $(ZCC_DIR)/.cc-stamp
	@mkdir -p $(dir $@)
	$(ZCC_CC) $(ZEFI_TARGET) -MMD -MP -c $< -o $@

else

UEFI_COMPILE := $(EFI_CC) $(EFI_CFLAGS)
UEFI_OBJECTS := \
	$(patsubst $(UEFI_LOADER)/%.c,$(BUILD)/uefi/%.o,$(filter $(UEFI_LOADER)/%,$(filter-out %/mem.c,$(ZEFI_SOURCES)))) \
	$(patsubst bootloader/common/%.c,$(BUILD)/uefi/common-%.o,$(filter bootloader/common/%,$(ZEFI_SOURCES))) \
	$(BUILD)/uefi/transition.o

$(BUILD)/uefi/BOOTX64.EFI: $(BUILD)/uefi/bootx64.o \
			   $(BUILD)/uefi/elf64.o \
			   $(BUILD)/uefi/framebuffer.o \
			   $(BUILD)/uefi/video.o \
			   $(BUILD)/uefi/logo.o \
			   $(BUILD)/uefi/common-logo-path.o \
			   $(BUILD)/uefi/common-boot-override.o \
			   $(BUILD)/uefi/boot-keys.o \
			   $(BUILD)/uefi/common-memory-map.o \
			   $(BUILD)/uefi/memory-map.o \
			   $(BUILD)/uefi/memory-map-v6.o \
			   $(BUILD)/uefi/runtime-map.o \
			   $(BUILD)/uefi/runtime-pages.o \
			   $(BUILD)/uefi/volume-discovery.o \
			   $(BUILD)/uefi/zedbsd-config.o \
			   $(BUILD)/uefi/root-config.o \
			   $(BUILD)/uefi/boot-settings.o \
			   $(BUILD)/uefi/root-copy.o \
			   $(BUILD)/uefi/menu-files.o \
			   $(BUILD)/uefi/menu-firmware.o \
			   $(BUILD)/uefi/common-boot-choice.o \
			   $(BUILD)/uefi/common-boot-config-edit.o \
			   $(BUILD)/uefi/common-boot-list.o \
			   $(BUILD)/uefi/common-ufs-read.o \
			   $(BUILD)/uefi/common-ok-device.o \
			   $(BUILD)/uefi/common-ok-forth.o \
			   $(BUILD)/uefi/common-ok-forth-run.o \
			   $(BUILD)/uefi/common-ok-line.o \
			   $(BUILD)/uefi/common-ok-screen.o \
			   $(BUILD)/uefi/common-ok-list.o \
			   $(BUILD)/uefi/menu-keys.o \
			   $(BUILD)/uefi/menu-wait.o \
			   $(BUILD)/uefi/menu-save.o \
			   $(BUILD)/uefi/screen.o \
			   $(BUILD)/uefi/text-view.o \
			   $(BUILD)/uefi/menu-run.o \
			   $(BUILD)/uefi/partitions.o \
			   $(BUILD)/uefi/disks.o \
			   $(BUILD)/uefi/disk-model.o \
			   $(BUILD)/uefi/disk-directory.o \
			   $(BUILD)/uefi/boot-entries.o \
			   $(BUILD)/uefi/machine-facts.o \
			   $(BUILD)/uefi/common-canvas.o \
			   $(BUILD)/uefi/common-gallant-font.o \
			   $(BUILD)/uefi/common-boot-mark.o \
			   $(BUILD)/uefi/common-text-screen.o \
			   $(BUILD)/uefi/common-smbios.o \
			   $(BUILD)/uefi/common-start-screen.o \
			   $(BUILD)/uefi/common-menu-font.o \
			   $(BUILD)/uefi/common-menu-font-data.o \
			   $(BUILD)/uefi/common-boot-menu.o \
			   $(BUILD)/uefi/common-boot-menu-cli.o \
			   $(BUILD)/uefi/common-boot-menu-config.o \
			   $(BUILD)/uefi/common-boot-menu-disks.o \
			   $(BUILD)/uefi/common-boot-menu-draw.o \
			   $(BUILD)/uefi/common-boot-menu-edits.o \
			   $(BUILD)/uefi/common-boot-menu-env.o \
			   $(BUILD)/uefi/common-boot-menu-options.o \
			   $(BUILD)/uefi/common-boot-menu-recovery.o \
			   $(BUILD)/uefi/transition.o \
			   $(UEFI_TOOLCHAIN_STAMP)
	$(EFI_LD) /subsystem:efi_application /entry:efi_main /base:0 /fixed:no /timestamp:0 /nodefaultlib /out:$@.tmp $(filter %.o,$^)
	@test -z "$$($(EFI_NM) -u $@.tmp | grep -Ev ' (__bss_start__|__bss_end__|__end__|___tls_start__|___tls_end__)$$')" || { $(EFI_NM) -u $@.tmp; exit 1; }
	@mv -f $@.tmp $@

$(BUILD)/uefi/bootx64.o: $(UEFI_LOADER)/bootx64.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/volume-discovery.o: $(UEFI_LOADER)/volume-discovery.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/framebuffer.o: $(UEFI_LOADER)/framebuffer.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/logo.o: $(UEFI_LOADER)/logo.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/common-logo-path.o: bootloader/common/logo-path.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-ufs-read.o: bootloader/common/ufs-read.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-ok-device.o: bootloader/common/ok-device.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-ok-forth.o: bootloader/common/ok-forth.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-ok-forth-run.o: bootloader/common/ok-forth-run.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-ok-line.o: bootloader/common/ok-line.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-ok-screen.o: bootloader/common/ok-screen.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-ok-list.o: bootloader/common/ok-list.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/root-config.o: $(UEFI_LOADER)/root-config.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/boot-settings.o: $(UEFI_LOADER)/boot-settings.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/root-copy.o: $(UEFI_LOADER)/root-copy.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/menu-files.o: $(UEFI_LOADER)/menu-files.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/menu-firmware.o: $(UEFI_LOADER)/menu-firmware.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/common-boot-choice.o: bootloader/common/boot-choice.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-config-edit.o: bootloader/common/boot-config-edit.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-list.o: bootloader/common/boot-list.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-override.o: bootloader/common/boot-override.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/boot-keys.o: $(UEFI_LOADER)/boot-keys.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/memory-map-v6.o: $(UEFI_LOADER)/memory-map-v6.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/runtime-map.o: $(UEFI_LOADER)/runtime-map.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/runtime-pages.o: $(UEFI_LOADER)/runtime-pages.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/common-memory-map.o: $(UEFI_LOADER)/../common/memory-map.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/video.o: $(UEFI_LOADER)/video.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/zedbsd-config.o: $(UEFI_LOADER)/zedbsd-config.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/elf64.o: $(UEFI_LOADER)/elf64.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/memory-map.o: $(UEFI_LOADER)/memory-map.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/menu-keys.o: $(UEFI_LOADER)/menu-keys.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/menu-wait.o: $(UEFI_LOADER)/menu-wait.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/screen.o: $(UEFI_LOADER)/screen.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/text-view.o: $(UEFI_LOADER)/text-view.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/menu-save.o: $(UEFI_LOADER)/menu-save.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/menu-run.o: $(UEFI_LOADER)/menu-run.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/partitions.o: $(UEFI_LOADER)/partitions.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/disks.o: $(UEFI_LOADER)/disks.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/disk-model.o: $(UEFI_LOADER)/disk-model.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/disk-directory.o: $(UEFI_LOADER)/disk-directory.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/boot-entries.o: $(UEFI_LOADER)/boot-entries.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-canvas.o: bootloader/common/canvas.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-gallant-font.o: bootloader/common/gallant-font.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-mark.o: bootloader/common/boot-mark.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-text-screen.o: bootloader/common/text-screen.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/machine-facts.o: $(UEFI_LOADER)/machine-facts.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -c $< -o $@

$(BUILD)/uefi/common-smbios.o: bootloader/common/smbios.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-start-screen.o: bootloader/common/start-screen.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-menu-font.o: bootloader/common/menu-font.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-menu-font-data.o: bootloader/common/menu-font-data.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-menu.o: bootloader/common/boot-menu.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-menu-cli.o: bootloader/common/boot-menu-cli.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-menu-config.o: bootloader/common/boot-menu-config.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-menu-draw.o: bootloader/common/boot-menu-draw.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-menu-disks.o: bootloader/common/boot-menu-disks.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-menu-edits.o: bootloader/common/boot-menu-edits.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-menu-env.o: bootloader/common/boot-menu-env.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/common-boot-menu-options.o: bootloader/common/boot-menu-options.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -Iinclude -c $< -o $@

$(BUILD)/uefi/common-boot-menu-recovery.o: bootloader/common/boot-menu-recovery.c
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -I. -c $< -o $@

$(BUILD)/uefi/transition.o: $(UEFI_LOADER)/transition.S
	@mkdir -p $(dir $@)
	$(EFI_CC) -m64 -mno-red-zone -MMD -MP -c $< -o $@

endif

# The loader's objects follow the record, and the headers they include: the
# compiler writes each object's header list beside it, and the next run reads
# them.
$(UEFI_OBJECTS): $(UEFI_TOOLCHAIN_STAMP)

-include $(UEFI_OBJECTS:.o=.d)

#
# BIOS bootloaders
#

BIOS_OBJECTS := \
	$(BUILD)/bootloader/stage1.o \
	$(BUILD)/bootloader/stage1-native.o \
	$(BUILD)/bootloader/stage2-chain.o \
	$(BUILD)/bootloader/partition-pbr.o \
	$(BUILD)/bootloader/bootzbsd.o \
	$(BUILD)/bootloader/bios-zedbsd-config.i386.o \
	$(BUILD)/bootloader/bios-fat-directory.i386.o \
	$(BUILD)/bootloader/bios-logo.i386.o \
	$(BUILD)/bootloader/common-logo-path.i386.o \
	$(BUILD)/bootloader/bios-memory-map.i386.o \
	$(BUILD)/bootloader/common-memory-map.i386.o

# The objects follow the compile commands, which are written in this file, and
# the headers they include, which the compiler lists beside each object.
$(BIOS_OBJECTS): mk/platform-x86_64/bootloader.mk
$(BIOS_OBJECTS): CC += -MMD -MP

-include $(BIOS_OBJECTS:.o=.d)

# Stage1: MBR
$(BUILD)/bootloader/stage1.bin: $(BUILD)/bootloader/stage1.elf
	$(OBJCOPY) -O binary -j .text $< $@
	@test $$(stat -c%s $@) -eq 512

$(BUILD)/bootloader/stage1.elf: $(BUILD)/bootloader/stage1.o $(BIOS_LOADER)/stage1.ld
	$(LD) -m elf_i386 -T $(BIOS_LOADER)/stage1.ld $< -o $@

$(BUILD)/bootloader/stage1.o: $(BIOS_LOADER)/stage1.S
	@mkdir -p $(dir $@)
	$(CC) -m32 -I. -DZBL_STAGE2_LBA_OVERRIDE=34 -x assembler-with-cpp -c $< -o $@

$(BUILD)/bootloader/stage1-native.bin: $(BUILD)/bootloader/stage1-native.elf
	$(OBJCOPY) -O binary -j .text $< $@
	@test $$(stat -c%s $@) -eq 512

$(BUILD)/bootloader/stage1-native.elf: $(BUILD)/bootloader/stage1-native.o $(BIOS_LOADER)/stage1.ld
	$(LD) -m elf_i386 -T $(BIOS_LOADER)/stage1.ld $< -o $@

$(BUILD)/bootloader/stage1-native.o: $(BIOS_LOADER)/stage1.S
	@mkdir -p $(dir $@)
	$(CC) -m32 -I. -x assembler-with-cpp -c $< -o $@

# Stage2: Sectors after MBR. Loads the PBR.
$(BUILD)/bootloader/stage2-chain.bin: $(BUILD)/bootloader/stage2-chain.raw mk/tools/finalize-bios-stage2.py
	$(PYTHON) mk/tools/finalize-bios-stage2.py --machine pcat $< $@

$(BUILD)/bootloader/stage2-chain.raw: $(BUILD)/bootloader/stage2-chain.elf
	$(OBJCOPY) -O binary -j .text $< $@

$(BUILD)/bootloader/stage2-chain.elf: $(BUILD)/bootloader/stage2-chain.o $(BIOS_LOADER)/stage2.ld
	$(LD) -m elf_i386 -T $(BIOS_LOADER)/stage2.ld $< -o $@

$(BUILD)/bootloader/stage2-chain.o: $(BIOS_LOADER)/stage2-chain.S
	@mkdir -p $(dir $@)
	$(CC) -m32 -I. -x assembler-with-cpp -c $< -o $@

# Stage3: PBR. Loads BOOTZBSD.EXE.
$(BUILD)/bootloader/partition-pbr.bin: $(BUILD)/bootloader/partition-pbr.elf
	$(OBJCOPY) -O binary -j .text $< $@
	@test $$(stat -c%s $@) -eq 2048

$(BUILD)/bootloader/partition-pbr.elf: $(BUILD)/bootloader/partition-pbr.o
	$(LD) -m elf_i386 --image-base=0 -Ttext=0 -e _start $< -o $@

$(BUILD)/bootloader/partition-pbr.o: $(BIOS_LOADER)/partition-pbr.S \
	bootloader/include/stage2-header.inc
	@mkdir -p $(dir $@)
	$(CC) -m32 -I. -x assembler-with-cpp -c $< -o $@

# Final Stage: BIOS/DOS dual-purpose bootloader.
$(BUILD)/bootloader/BOOTZBSD.EXE: $(BUILD)/bootloader/bootzbsd.bin
	$(PYTHON) mk/tools/make-mz-exe.py --entry 0x20 $< $@

$(BUILD)/bootloader/bootzbsd.bin: $(BUILD)/bootloader/bootzbsd.raw mk/tools/finalize-bios-stage2.py
	$(PYTHON) mk/tools/finalize-bios-stage2.py --machine pcat $< $@

$(BUILD)/bootloader/bootzbsd.raw: $(BUILD)/bootloader/bootzbsd.elf
	$(OBJCOPY) -O binary -j .text $< $@

$(BUILD)/bootloader/bootzbsd.elf: $(BUILD)/bootloader/bootzbsd.o \
				  $(BUILD)/bootloader/bios-zedbsd-config.i386.o \
				  $(BUILD)/bootloader/bios-logo.i386.o \
				  $(BUILD)/bootloader/common-logo-path.i386.o \
				  $(BUILD)/bootloader/bios-fat-directory.i386.o \
				  $(BUILD)/bootloader/bios-memory-map.i386.o \
				  $(BUILD)/bootloader/common-memory-map.i386.o \
				  $(BIOS_LOADER)/bootzbsd.ld
	$(LD) -m elf_i386 -T $(BIOS_LOADER)/bootzbsd.ld $(filter %.o,$^) -o $@

$(BUILD)/bootloader/bootzbsd.o: $(BIOS_LOADER)/bootzbsd.S \
				bootloader/bios/fat-directory.h \
				bootloader/bios/logo.h \
				bootloader/common/logo-path.h \
				bootloader/include/disk-layout.inc \
				bootloader/include/stage2-header.inc \
				bootloader/include/mbr.inc \
				bootloader/include/fat16.inc \
				bootloader/include/elf.inc \
				bootloader/include/amd64-handoff.h \
				bootloader/include/boot-parameter-handoff.h \
				bootloader/include/boot-parameter-record.inc \
				bootloader/uefi/zedbsd-config.h \
				include/kern/boot.h \
				include/kern/boot-parameters.def
	@mkdir -p $(dir $@)
	$(CC) -m32 -I. -x assembler-with-cpp -c $< -o $@

$(BUILD)/bootloader/bios-zedbsd-config.i386.o: bootloader/uefi/zedbsd-config.c
	@mkdir -p $(dir $@)
	$(CC) -m16 -march=i386 -mtune=i386 -Os -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-builtin -Wall -Wextra -Werror -I. -c $< -o $@

$(BUILD)/bootloader/bios-fat-directory.i386.o: bootloader/bios/fat-directory.c
	@mkdir -p $(dir $@)
	$(CC) -m16 -march=i386 -mtune=i386 -Os -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-builtin -Wall -Wextra -Werror -I. -c $< -o $@

$(BUILD)/bootloader/bios-logo.i386.o: bootloader/bios/logo.c
	@mkdir -p $(dir $@)
	$(CC) -m16 -march=i386 -mtune=i386 -Os -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-builtin -Wall -Wextra -Werror -I. -c $< -o $@

$(BUILD)/bootloader/common-logo-path.i386.o: bootloader/common/logo-path.c
	@mkdir -p $(dir $@)
	$(CC) -m16 -march=i386 -mtune=i386 -Os -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-builtin -Wall -Wextra -Werror -I. -c $< -o $@

$(BUILD)/bootloader/bios-memory-map.i386.o: bootloader/bios/memory-map.c bootloader/common/memory-map.h bootloader/bios/memory-map.h bootloader/include/amd64-handoff.h
	@mkdir -p $(dir $@)
	$(CC) -m16 -march=i386 -mtune=i386 -Os -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-builtin -Wall -Wextra -Werror -I. -c $< -o $@

$(BUILD)/bootloader/common-memory-map.i386.o: bootloader/common/memory-map.c bootloader/common/memory-map.h bootloader/bios/memory-map.h bootloader/include/amd64-handoff.h
	@mkdir -p $(dir $@)
	$(CC) -m16 -march=i386 -mtune=i386 -Os -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-builtin -Wall -Wextra -Werror -I. -c $< -o $@
