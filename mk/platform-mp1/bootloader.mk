# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Moonphaser SoC v1 machine-mode firmware and boot loader
#
# The firmware is zedBSD's SBI (bootloader/sbi), which the card carries as a
# file the loader reads.  The loader (bootloader/mp1) is two stages the boot
# ROM starts from the card's first blocks.  Both are compiled by the kernel's
# compiler, KERNEL_TOOLCHAIN, and linked and flattened by LLVM's tools.
#

MP1_SBI_DIR    := $(BUILD)/sbi
MP1_LOADER_DIR := $(BUILD)/mp1-loader

# The firmware file the card carries; another file can be given instead, and
# then the firmware of this tree is not built.
MP1_FIRMWARE ?= $(MP1_SBI_DIR)/firmware.bin

# The harts have no compressed instructions, and the images run from fixed
# addresses in machine mode.
MP1_FIRMWARE_CFLAGS := -march=rv64ima_zicsr_zifencei -mabi=lp64 -mcmodel=medany -mno-relax -ffreestanding -fno-pic -Os -Wall -Wextra -Werror

# The compiler of these images.  zcc is told only the library's headers of the
# tree, so that building the loader does not need the sysroot, and it is
# brought up to date before the images are compiled.
ifeq ($(KERNEL_TOOLCHAIN),zcc)
MP1_FIRMWARE_CC := $(ZCC_CC) --target=riscv64-zedbsd -nostdinc -isystem include/libc
MP1_FIRMWARE_CC_DEPENDS := $(ZCC_DIR)/.cc-stamp
else
MP1_FIRMWARE_CC := $(TARGET_CLANG) --target=riscv64-unknown-elf
MP1_FIRMWARE_CC_DEPENDS :=
endif

MP1_SBI_C := \
	bootloader/sbi/main.c \
	bootloader/sbi/trap.c \
	bootloader/sbi/emulate.c \
	bootloader/sbi/call.c \
	bootloader/sbi/hart.c \
	bootloader/sbi/timer.c \
	bootloader/sbi/uart.c \
	bootloader/sbi/reset.c \
	bootloader/sbi/dtb.c \
	bootloader/common/fdt-walk.c

MP1_SBI_S := \
	bootloader/sbi/start.S \
	bootloader/sbi/trap.S

# What both stages of the loader are linked with.
MP1_LOADER_C := \
	bootloader/mp1/sd.c \
	bootloader/mp1/uart.c \
	bootloader/mp1/crc32.c \
	bootloader/mp1/stop.c

MP1_STAGE1_C := bootloader/mp1/stage1.c

MP1_STAGE1_S := bootloader/mp1/stage1.S

MP1_STAGE2_C := \
	bootloader/mp1/stage2.c \
	bootloader/mp1/boot-plan.c \
	bootloader/mp1/fdt-fill.c \
	bootloader/common/fat32-read.c \
	bootloader/common/gpt-read.c \
	bootloader/bios/fat-directory.c \
	bootloader/common/fdt-walk.c \
	bootloader/uefi/zedbsd-config.c \
	bootloader/uefi/elf64.c

MP1_STAGE2_S := bootloader/mp1/stage2.S

# The objects keep their source's path, and an assembly file's object keeps
# ".S" in its name, as trap.c and trap.S, or stage1.c and stage1.S, would
# otherwise make the same name.
MP1_SBI_OBJS := \
	$(patsubst %.S,$(MP1_SBI_DIR)/%.S.o,$(MP1_SBI_S)) \
	$(patsubst %.c,$(MP1_SBI_DIR)/%.o,$(MP1_SBI_C))
MP1_LOADER_OBJS := $(patsubst %.c,$(MP1_LOADER_DIR)/%.o,$(MP1_LOADER_C))
MP1_STAGE1_OBJS := \
	$(patsubst %.S,$(MP1_LOADER_DIR)/%.S.o,$(MP1_STAGE1_S)) \
	$(patsubst %.c,$(MP1_LOADER_DIR)/%.o,$(MP1_STAGE1_C)) \
	$(MP1_LOADER_OBJS)
MP1_STAGE2_OBJS := \
	$(patsubst %.S,$(MP1_LOADER_DIR)/%.S.o,$(MP1_STAGE2_S)) \
	$(patsubst %.c,$(MP1_LOADER_DIR)/%.o,$(MP1_STAGE2_C)) \
	$(MP1_LOADER_OBJS)
MP1_FIRMWARE_OBJS := $(sort $(MP1_SBI_OBJS) $(MP1_STAGE1_OBJS) $(MP1_STAGE2_OBJS))

# The objects follow the compile command: the record is written every time and
# replaced only when the command changes.
MP1_FIRMWARE_FLAGS_STAMP := $(BUILD)/.mp1-firmware-flags

.PHONY: FORCE_MP1_FIRMWARE_FLAGS
FORCE_MP1_FIRMWARE_FLAGS:
$(MP1_FIRMWARE_FLAGS_STAMP): FORCE_MP1_FIRMWARE_FLAGS
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(MP1_FIRMWARE_CC) $(MP1_FIRMWARE_CFLAGS)' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

$(MP1_FIRMWARE_OBJS): $(MP1_FIRMWARE_FLAGS_STAMP) $(KERNEL_TOOLCHAIN_STAMP) | $(MP1_FIRMWARE_CC_DEPENDS)

# The firmware includes its headers relative to its sources.
$(MP1_SBI_DIR)/%.o: %.c
	@echo "  CC      $<"
	@mkdir -p $(dir $@)
	@$(MP1_FIRMWARE_CC) $(MP1_FIRMWARE_CFLAGS) -MMD -MP -c $< -o $@

$(MP1_SBI_DIR)/%.S.o: %.S
	@echo "  AS      $<"
	@mkdir -p $(dir $@)
	@$(MP1_FIRMWARE_CC) $(MP1_FIRMWARE_CFLAGS) -MMD -MP -c $< -o $@

# The loader includes the shared parts by their path from the top of the tree.
$(MP1_LOADER_DIR)/%.o: %.c
	@echo "  CC      $<"
	@mkdir -p $(dir $@)
	@$(MP1_FIRMWARE_CC) $(MP1_FIRMWARE_CFLAGS) -I. -MMD -MP -c $< -o $@

$(MP1_LOADER_DIR)/%.S.o: %.S
	@echo "  AS      $<"
	@mkdir -p $(dir $@)
	@$(MP1_FIRMWARE_CC) $(MP1_FIRMWARE_CFLAGS) -I. -MMD -MP -c $< -o $@

-include $(MP1_FIRMWARE_OBJS:.o=.d)

$(MP1_SBI_DIR)/firmware.elf: $(MP1_SBI_OBJS) bootloader/sbi/link.ld
	@echo "  LD      sbi/firmware.elf"
	@$(LD) -m elf64lriscv --gc-sections --no-relax -nostdlib -T bootloader/sbi/link.ld $(MP1_SBI_OBJS) -o $@.tmp
	@mv -f $@.tmp $@

$(MP1_SBI_DIR)/firmware.bin: $(MP1_SBI_DIR)/firmware.elf
	@$(OBJCOPY) -O binary $< $@.tmp
	@mv -f $@.tmp $@

$(MP1_LOADER_DIR)/stage1.elf: $(MP1_STAGE1_OBJS) bootloader/mp1/stage1.ld
	@echo "  LD      mp1-loader/stage1.elf"
	@$(LD) -m elf64lriscv -T bootloader/mp1/stage1.ld $(MP1_STAGE1_OBJS) -o $@.tmp
	@mv -f $@.tmp $@

$(MP1_LOADER_DIR)/stage1.bin: $(MP1_LOADER_DIR)/stage1.elf
	@$(OBJCOPY) -O binary $< $@.tmp
	@mv -f $@.tmp $@

$(MP1_LOADER_DIR)/stage2.elf: $(MP1_STAGE2_OBJS) bootloader/mp1/stage2.ld
	@echo "  LD      mp1-loader/stage2.elf"
	@$(LD) -m elf64lriscv -T bootloader/mp1/stage2.ld $(MP1_STAGE2_OBJS) -o $@.tmp
	@mv -f $@.tmp $@

# stage2.bin is the image with its header filled in, as the card holds it.
$(MP1_LOADER_DIR)/stage2.raw: $(MP1_LOADER_DIR)/stage2.elf
	@$(OBJCOPY) -O binary $< $@.tmp
	@mv -f $@.tmp $@

$(MP1_LOADER_DIR)/stage2.bin: $(MP1_LOADER_DIR)/stage2.raw bootloader/mp1/tools/mp1-stage.py
	@echo "  SEAL    mp1-loader/stage2.bin"
	@$(PYTHON) bootloader/mp1/tools/mp1-stage.py seal $< $@.tmp
	@mv -f $@.tmp $@

.PHONY: bootloader-platform
bootloader-platform: $(MP1_FIRMWARE) $(MP1_LOADER_DIR)/stage1.bin $(MP1_LOADER_DIR)/stage2.bin
