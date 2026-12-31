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
	-DHAL_BOARD_MP1 \
	-DRISCV64_SYSTEM_WITHOUT_C \
	-DKERN_USER_ABI_RISCV64 \
	-DKERN_USER_ABI_LP64 \
	-DKERN_UAPI_NATIVE \
	-DZEDBSD_VERSION=\"$(VERSION)\" \
	$(KERN_CPPFLAGS) \
	$(CONFIG_CPPFLAGS)

KERN_CFLAGS := \
	--target=riscv64-unknown-zedbsd \
	-march=rv64ima_zicsr_zifencei \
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

# The board and platform sources: the SoC's own, or with CONFIG_MP1_QEMU_VIRT
# those of an emulator's virt board, to try the SoC's CPU code without the board.
ifeq ($(CONFIG_MP1_QEMU_VIRT),y)
MP1_BSP_SOURCES := \
	src/hal/riscv64/bsp-virt/board.c \
	src/hal/riscv64/bsp-virt/fwcfg.c \
	src/hal/riscv64/bsp-virt/framebuffer.c
MP1_PLATFORM_SOURCES := \
	src/kern/platform/riscv-virt.c \
	src/drivers/platform/riscv-virt/virt-pci.c \
	src/drivers/pci/pci-ecam-fdt.c
# The choice is also a compile flag, so that a change of it rebuilds the
# kernel: the source lists alone would leave the other board's kernel.
KERN_CPPFLAGS += -DCONFIG_MP1_QEMU_VIRT=1
else
MP1_BSP_SOURCES := src/hal/riscv64/bsp-mp1/board.c
MP1_PLATFORM_SOURCES := src/kern/platform/mp1.c
endif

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
	src/drivers/platform/pcat/graphics/vgafont.c \
	$(MP1_BSP_SOURCES) \
	src/hal/idle-suspend-unsupported.c

# HAL Assembly Sources
KERN_ASM += \
	src/hal/riscv64/locore.S \
	src/hal/riscv64/trap.S \
	src/hal/riscv64/dispatch.S

# Kernel Sources for the Moonphaser SoC v1
KERN_SOURCES += \
	$(MP1_PLATFORM_SOURCES) \
	src/drivers/generic/fdt.c \
	src/drivers/generic/ramdisk.c \
	src/drivers/generic/serial-console.c \
	src/drivers/serial/ns16550.c \
	src/drivers/serial/uart-line.c \
	src/drivers/disklabel/gpt.c \
	src/drivers/disklabel/pcat.c \
	src/drivers/disklabel/mbr.c
# The manual pages (man4/NAME.4) of the drivers above.
KERN_MANPAGES += ramdisk serial-console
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
$(BUILD)/vmunix: $(VMUNIX_OBJS) mk/platform-mp1/vmunix.ld
	@echo "  LD      vmunix"
	@mkdir -p $(dir $@)
	@$(LD) -m elf64lriscv --gc-sections --no-relax -z max-page-size=4096 -T mk/platform-mp1/vmunix.ld -nostdlib $(VMUNIX_OBJS) -o $@.tmp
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
