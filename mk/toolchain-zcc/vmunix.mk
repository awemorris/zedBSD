# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The kernel with zcc
#
# With KERNEL_TOOLCHAIN=zcc, the kernel is compiled by zedBSD's own cc, and
# its symbol and image tools are used.  It is still linked by LLVM's lld:
# the linker of zcc reads linker scripts too (ld(1)), but these make files do
# not link the kernel with it yet.  The platform's Makefile reads this file
# after its vmunix.mk, which defines the objects named here.
#

# The top-level Makefile passes this only when it is not the default.
KERNEL_TOOLCHAIN ?= llvm

# The record of the compiler the kernel objects were made with.  Both
# compilers make the same file names, so the record stands between the two
# builds: changing KERNEL_TOOLCHAIN rewrites it, and the objects, and so the
# kernel, are made again.
KERNEL_TOOLCHAIN_STAMP := $(BUILD)/.kernel-toolchain

.PHONY: kernel-toolchain-force
kernel-toolchain-force:

$(KERNEL_TOOLCHAIN_STAMP): kernel-toolchain-force
	@mkdir -p $(dir $@)
	@echo $(KERNEL_TOOLCHAIN) | cmp -s - $@ || echo $(KERNEL_TOOLCHAIN) > $@

$(VMUNIX_OBJS): $(KERNEL_TOOLCHAIN_STAMP)

# The commands of the kernel's rules, when the kernel's compiler is zcc.
ifeq ($(KERNEL_TOOLCHAIN),zcc)

# The variables belong to the kernel's targets and to what they are made
# from, so libc, the programs and the loaders keep their own commands.  zcc
# is a cross compiler and is told the sysroot of the build, which it asks for
# where only the library's headers are left out (-nostdlibinc).
ZCC_KERNEL_TARGETS := $(VMUNIX_OBJS) $(BUILD)/kernel.elf $(BUILD)/vmunix
$(ZCC_KERNEL_TARGETS): CC      := $(ZCC_CC) --sysroot=$(BUILD)/sysroot
$(ZCC_KERNEL_TARGETS): NM      := $(ZCC_NM)
$(ZCC_KERNEL_TARGETS): OBJCOPY := $(ZCC_OBJCOPY)

# zcc and these tools are brought up to date before the kernel is compiled;
# a newer zcc alone does not compile it again.
$(VMUNIX_OBJS): | $(ZCC_DIR)/.cc-stamp $(ZCC_NM) $(ZCC_OBJCOPY)

endif
