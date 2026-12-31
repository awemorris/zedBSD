# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include mk/kernel.mk

PLATFORM_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
REPO_ROOT    ?= $(abspath $(PLATFORM_DIR)/../..)

KERN_CPPFLAGS := \
	--target=riscv64-unknown-zedbsd \
	-nostdlibinc \
	-I$(BUILD)/gen \
	-Iinclude \
	-Isrc \
	-I. \
	-Isrc/hal/riscv64 \
	-D__ZEDBSD__ \
	-DHAL_ARCH_RISCV64 \
	-DHAL_BOARD_VISIONFIVE2 \
	-DKERN_USER_ABI_RISCV64 \
	-DKERN_USER_ABI_LP64 \
	-DKERN_UAPI_NATIVE \
	-DZEDBSD_VERSION=\"$(VERSION)\" \
	$(KERN_CPPFLAGS) \
	$(CONFIG_CPPFLAGS)

KERN_CFLAGS := \
	--target=riscv64-unknown-zedbsd \
	-march=rv64imac_zicsr_zifencei \
	-mabi=lp64 \
	-mcmodel=medany \
	-mno-relax \
	-ffreestanding \
	-fno-pic \
	-fno-pie \
	-fno-stack-protector \
	-fno-asynchronous-unwind-tables \
	-fno-unwind-tables \
	-fno-common \
	-ffunction-sections \
	-fdata-sections \
	-Os \
	-Wall \
	-Wextra \
	-Werror \
	-fno-builtin

# HAL C Sources
KERN_SOURCES += \
	src/hal/riscv64/cmain.c \
	src/hal/riscv64/bootinfo.c \
	src/hal/riscv64/fdt.c \
	src/hal/riscv64/sbi.c \
	src/hal/riscv64/percpu.c \
	src/hal/riscv64/smp.c \
	src/hal/riscv64/int.c \
	src/hal/riscv64/irq.c \
	src/hal/riscv64/plic.c \
	src/hal/riscv64/clock.c \
	src/hal/riscv64/page.c \
	src/hal/riscv64/space.c \
	src/hal/riscv64/window.c \
	src/hal/riscv64/task.c \
	src/hal/riscv64/debug.c \
	src/hal/riscv64/asm.c \
	src/hal/riscv64/lib.c \
	src/hal/riscv64/loader.c \
	src/hal/riscv64/cons.c \
	src/hal/riscv64/fbcons.c \
	bootloader/common/gallant-font.c \
	src/drivers/generic/text-draw.c \
	src/hal/riscv64/bsp-visionfive2/board.c \
	src/hal/idle-suspend-unsupported.c

# HAL Assembly Sources
KERN_ASM += \
	src/hal/riscv64/locore.S \
	src/hal/riscv64/trap.S \
	src/hal/riscv64/dispatch.S

# Kernel Sources for Vision Five 2
KERN_SOURCES += \
	src/kern/platform/visionfive2.c \
	src/drivers/generic/fdt.c \
	src/drivers/generic/ramdisk.c \
	src/drivers/serial/ns16550.c \
	src/drivers/serial/uart-line.c \
	src/drivers/generic/serial-console.c \
	src/drivers/generic/boot-fb.c \
	src/drivers/generic/fb-text.c \
	src/drivers/platform/pcat/graphics/vgafont.c \
	src/drivers/platform/visionfive2/vf2-syscon.c \
	src/drivers/platform/visionfive2/vf2-crg.c \
	src/drivers/platform/visionfive2/vf2-pinctrl.c \
	src/drivers/platform/visionfive2/vf2-mmc.c \
	src/drivers/mmc/dw-mmc.c \
	src/drivers/mmc/mmc-slot.c \
	src/drivers/disklabel/gpt.c \
	src/drivers/disklabel/pcat.c \
	src/drivers/disklabel/mbr.c \
	src/drivers/dma/dw-axi-dmac.c \
	src/drivers/platform/visionfive2/vf2-dmac.c \
	src/drivers/platform/visionfive2/vf2-pwmdac.c \
	src/drivers/platform/visionfive2/vf2-pcie.c \
	src/drivers/pci/pci-plda.c
# The manual pages (man4/NAME.4) of the drivers above.
KERN_MANPAGES += ramdisk serial-console graphics-bootlfb dw-mmc vf2-audio
# A driver this file takes in on its own may also be in a block of mk/kernel.mk,
# so each page is named once.
KERN_MANPAGES := $(sort $(KERN_MANPAGES))

VMUNIX_OBJS := \
	$(sort $(patsubst %.c,$(BUILD)/%.o,$(KERN_SOURCES))) \
	$(sort $(patsubst %.S,$(BUILD)/%.o,$(KERN_ASM)))

.PHONY: vmunix-platform
vmunix-platform: $(BUILD)/vmunix

# Written to $@.tmp and moved after the checks, so a failed check leaves
# no $@ that the next make would take as up to date.
$(BUILD)/vmunix: $(VMUNIX_OBJS) mk/platform-vf2/vmunix.ld
	@echo "  LD      vmunix"
	@mkdir -p $(dir $@)
	@$(LD) -m elf64lriscv --gc-sections --no-relax -z max-page-size=4096 -T mk/platform-vf2/vmunix.ld -nostdlib $(VMUNIX_OBJS) -o $@.tmp
	@test -z "$$($(NM) -u $@.tmp | awk '$$1 == "U"')" || { $(NM) -u $@.tmp; exit 1; }
	@mv -f $@.tmp $@

# Build rule for C sources
$(BUILD)/%.o: %.c
	@echo "  CC      $<"
	@mkdir -p $(dir $@)
	@$(CC) $(KERN_CPPFLAGS) $(KERN_CFLAGS) -c $< -o $@

# Build rule for Assembly sources
$(BUILD)/%.o: %.S
	@echo "  AS      $<"
	@mkdir -p $(dir $@)
	@$(CC) $(KERN_CPPFLAGS) $(KERN_CFLAGS) -D_ASM_SRC_ -c $< -o $@
