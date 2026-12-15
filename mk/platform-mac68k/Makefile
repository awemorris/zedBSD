# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include mk/config.mk
include mk/platform-mac68k/defaults.mk
include $(ZEDBSD_CONFIGMK)

include mk/toolchain-gcc/gcc.mk
.PHONY: toolchain-platform toolchain-cached-platform
toolchain-platform: toolchain-gcc
toolchain-cached-platform: toolchain-gcc-cached

include mk/platform-mac68k/libc.mk
include mk/platform-mac68k/sysroot.mk
include mk/platform-mac68k/vmunix.mk
include mk/platform-mac68k/firmware.mk
include mk/platform-mac68k/bootloader.mk
include mk/platform-mac68k/programs.mk
include mk/platform-mac68k/rootfs.mk
include mk/platform-mac68k/image.mk

# Rebuild tracking: objects follow their flags and headers.  It refers to
# the object lists and the flags the files above define, so it comes last.
include mk/tracking.mk
