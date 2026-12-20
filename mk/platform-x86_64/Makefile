# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include mk/config.mk
include mk/platform-x86_64/defaults.mk
include $(ZEDBSD_CONFIGMK)

include mk/toolchain-llvm/llvm.mk
.PHONY: toolchain-platform toolchain-cached-platform
toolchain-platform: toolchain-llvm
toolchain-cached-platform: toolchain-llvm-cached

include mk/toolchain-zcc/zcc.mk
.PHONY: toolchain-platform-zcc
toolchain-platform-zcc: toolchain-zcc

include mk/platform-x86_64/libc.mk
include mk/platform-x86_64/sysroot.mk
include mk/platform-x86_64/vmunix.mk
include mk/platform-x86_64/firmware.mk
include mk/platform-x86_64/bootloader.mk
include mk/platform-x86_64/programs.mk
include mk/platform-x86_64/rootfs.mk
include mk/platform-x86_64/image.mk

# Rebuild tracking: objects follow their flags and headers.  It refers to
# the object lists and the flags the files above define, so it comes last.
include mk/tracking.mk
