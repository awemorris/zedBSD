# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Project Toplevel Makefile

MAKEFLAGS += -r
.SUFFIXES:

all: disk

world: disk

help:
	@echo "zedBSD Build System"
	@echo ""
	@echo "Usage: make [target]"
	@echo ""
	@echo "Targets:"
	@echo "  world      - Everything."
	@echo "  toolchain  - Setup the build environment."
	@echo "  toolchain-zcc - Build zedBSD's own cc and binary tools for the host."
	@echo "  vmunix     - Build the kernel image."
	@echo "  userland   - Build the userland."
	@echo "  disk       - Build the boot disk image."

# Default configuration file.
CONFIGMK       := config.mk

# Host toolchain
HOST_CC        := cc
HOST_CXX       := c++
PYTHON         := /usr/bin/python3

# Version String
VERSION        := 1.0.0
ZEDBSD_GIT_COMMIT := $(or $(shell git rev-parse --short=10 HEAD 2>/dev/null),unknown)
ZEDBSD_GIT_DATE   := $(or $(shell git log -1 --format=%cs 2>/dev/null),unknown)
ZEDBSD_BUILD_ID   := $(ZEDBSD_GIT_COMMIT) $(ZEDBSD_GIT_DATE)

# LTO setting. (full, thin, none)
KERNEL_LTO     := full

# Indicates that the build is done by the toplevel Makefile
TOPLEVEL_BUILD := 1

# Import the current developer configuration.
include $(CONFIGMK)

# If PLATFORM is empty, show a prompt and let user input.
ifeq ($(PLATFORM),)
$(info PLATFORM is not set. Please specify the target platform, e.g., make PLATFORM=x86_64)
$(info )
$(info Platforms:)
$(info   x86_64 (architecture: x86_64,  board: pcat))
$(info   rpi5   (architecture: arm64,   board: rpi5))
$(info   rpi4   (architecture: arm64,   board: rpi4))
$(info   vf2    (architecture: riscv64, board: vf2))
$(info   mp1    (architecture: riscv64, board: mp1))
$(info   i386   (architecture: i386,    board: pcat))
$(info   pc9821 (architecture: i386,    board: pc98))
$(info   pc9801ns (architecture: i386,    board: pc98))
$(error PLATFORM is not set)
endif

# The architecture and the board the platform make builds for: the
# override lines of the platform's defaults.mk, which win over the
# configuration and the command line there; the configured values when the
# platform names none.
PLATFORM_ARCHITECTURE := $(or $(strip $(shell sed -n 's/^override ARCHITECTURE *:= *//p' \
	mk/platform-$(PLATFORM)/defaults.mk 2>/dev/null)),$(ARCHITECTURE))
PLATFORM_BOARD := $(or $(strip $(shell sed -n 's/^override BOARD *:= *//p' \
	mk/platform-$(PLATFORM)/defaults.mk 2>/dev/null)),$(BOARD))

# Show the current configuration.
$(info PLATFORM:     $(PLATFORM))
$(info ARCHITECTURE: $(PLATFORM_ARCHITECTURE))
$(info BOARD:        $(PLATFORM_BOARD))

# Deterimine the build directory.
USERLAND_TOOLCHAIN ?= llvm
ifeq ($(USERLAND_TOOLCHAIN),zcc)
BUILD := build/$(PLATFORM)-zcc
else ifeq ($(USERLAND_TOOLCHAIN),llvm)
BUILD := build/$(PLATFORM)
else
$(error USERLAND_TOOLCHAIN must be llvm or zcc)
endif

# The compiler of the kernel: llvm, or zcc (mk/toolchain-zcc/vmunix.mk).
# The linker of the kernel is LLVM's in either case.
KERNEL_TOOLCHAIN ?= llvm
ifneq ($(KERNEL_TOOLCHAIN),llvm)
ifneq ($(KERNEL_TOOLCHAIN),zcc)
$(error KERNEL_TOOLCHAIN must be llvm or zcc)
endif
endif

EXPORT_LIST := \
	BUILD=$(abspath $(BUILD)) \
	ZEDBSD_CONFIGMK=$(abspath $(CONFIGMK)) \
	HOST_CC=$(HOST_CC) \
	HOST_CXX=$(HOST_CXX) \
	PYTHON=$(PYTHON) \
	VERSION=$(VERSION) \
	KERNEL_LTO=$(KERNEL_LTO) \
	TOPLEVEL_BUILD=$(TOPLEVEL_BUILD) \
	$(if $(filter-out llvm,$(USERLAND_TOOLCHAIN)),USERLAND_TOOLCHAIN=$(USERLAND_TOOLCHAIN)) \
	$(if $(filter-out llvm,$(KERNEL_TOOLCHAIN)),KERNEL_TOOLCHAIN=$(KERNEL_TOOLCHAIN))

toolchain:
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile toolchain-platform $(EXPORT_LIST)

toolchain-zcc:
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile toolchain-platform-zcc $(EXPORT_LIST)

# The bootloader and the kernel's linker are LLVM's also when the userland is
# zcc's, whose toolchain target does not make LLVM.
KERNEL_LOADER_LLVM :=
ifeq ($(USERLAND_TOOLCHAIN),zcc)
KERNEL_LOADER_LLVM := toolchain-llvm
endif

# A userland of zcc asks for toolchain-zcc by itself as well as through
# toolchain, which builds zcc then: the two makes write the same files, so one
# waits for the other.
ifeq ($(USERLAND_TOOLCHAIN),zcc)
toolchain: toolchain-zcc
endif

# A kernel of zcc's reads the same host tools, so it waits for them too.
ifeq ($(KERNEL_TOOLCHAIN),zcc)
vmunix bootloader: toolchain-zcc
endif

.PHONY: toolchain-llvm
toolchain-llvm:
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile toolchain-llvm $(EXPORT_LIST)

toolchain-cached:
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile toolchain-cached-platform $(EXPORT_LIST)

bootloader: firmware $(KERNEL_LOADER_LLVM)
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile bootloader-platform $(EXPORT_LIST)

firmware: toolchain
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile firmware-platform $(EXPORT_LIST)

firmware-licenses:
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile firmware-licenses-platform $(EXPORT_LIST)

firmware-licenses-pending:
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile firmware-licenses-pending-platform $(EXPORT_LIST)

libc: toolchain
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile libc-platform $(EXPORT_LIST)

sysroot: libc
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile sysroot-platform $(EXPORT_LIST)

vmunix: sysroot $(KERNEL_LOADER_LLVM)
	@mkdir -p $(BUILD)/gen $(BUILD)/sysroot/usr/include
	@printf '#ifndef KERN_BUILD_ID_H\n#define KERN_BUILD_ID_H\n#define ZEDBSD_BUILD_ID "%s"\n#endif\n' "$(ZEDBSD_BUILD_ID)" > $(BUILD)/gen/kern-build-id.h.tmp
	@if cmp -s $(BUILD)/gen/kern-build-id.h.tmp $(BUILD)/gen/kern-build-id.h 2>/dev/null; then \
		:; \
	else \
		mv $(BUILD)/gen/kern-build-id.h.tmp $(BUILD)/gen/kern-build-id.h; \
	fi
	@if cmp -s $(BUILD)/gen/kern-build-id.h $(BUILD)/sysroot/usr/include/kern-build-id.h 2>/dev/null; then \
		:; \
	else \
		cp $(BUILD)/gen/kern-build-id.h $(BUILD)/sysroot/usr/include/kern-build-id.h; \
	fi
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile vmunix-platform $(EXPORT_LIST)

userland: sysroot $(if $(filter zcc,$(USERLAND_TOOLCHAIN)),toolchain-zcc)
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile programs $(EXPORT_LIST)

rootfs: vmunix userland
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile rootfs-platform $(EXPORT_LIST)

disk: vmunix rootfs firmware bootloader
	$(MAKE) -f mk/platform-$(PLATFORM)/Makefile image-platform $(EXPORT_LIST)

# Cross targets.
include mk/cross-env.mk
