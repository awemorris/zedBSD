# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# libc and the sysroot with zcc
#
# With USERLAND_TOOLCHAIN=zcc, libc, the start files, the run-time loader,
# the compiler runtime and the sysroot are built by the same tools as the
# programs.  The platform's Makefile reads this file after its libc.mk and
# sysroot.mk, which define the targets named here.
#

# The commands of the libc and sysroot rules, when the userland's toolchain is zcc.
ifeq ($(USERLAND_TOOLCHAIN),zcc)

# The variables belong to these targets and to what they are made from, so
# the kernel and the loaders keep their own commands.
ZCC_SYSROOT_TARGETS := $(LIBC_ALL_TARGETS) $(SYSROOT_COMPLETE_STAMP)
$(ZCC_SYSROOT_TARGETS): CC      := $(ZCC_CC)
$(ZCC_SYSROOT_TARGETS): LD      := $(ZCC_LD)
$(ZCC_SYSROOT_TARGETS): AR      := $(ZCC_AR)
$(ZCC_SYSROOT_TARGETS): NM      := $(ZCC_NM)
$(ZCC_SYSROOT_TARGETS): READELF := $(ZCC_READELF)

# zcc is brought up to date before libc and the sysroot are made with it; a newer zcc alone does not make them again.
$(ZCC_SYSROOT_TARGETS): | $(ZCC_DIR)/.cc-stamp

# The program that checks the sysroot is linked with the layout zcc gives by itself, as the programs of the userland are.
SYSROOT_SMOKE_LDFLAGS :=

endif
