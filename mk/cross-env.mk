# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# cross-env: the entry points for building third-party software for the
# configured platform on the build machine.  After the sysroot, it writes to
# $(BUILD)/cross/:
#
#   environment.sh      CC, CXX, AR, PKG_CONFIG and the rest, for a configure
#                       script or a ports tree to source
#   bin/zedbsd-*        compiler and tool wrappers that add the target, the
#                       sysroot and zedBSD's link contract
#   zedbsd.cmake        a CMake toolchain file, with zedbsd.cache
#   meson-cross.ini     a Meson cross file, with meson-native.ini
#   lib/                the shared libraries a program links against
#
# The generators are the ones the in-tree external packages use, so the two
# give the same result.  Nothing here runs unless cross-env is named.
#

CROSS_ENV_BUILD := $(abspath $(BUILD))
CROSS_ENV_DIR := $(CROSS_ENV_BUILD)/cross
CROSS_ENV_LINK_DIR := $(CROSS_ENV_DIR)/lib
CROSS_ENV_SYSROOT := $(CROSS_ENV_BUILD)/sysroot
CROSS_ENV_DYNAMIC := $(CROSS_ENV_BUILD)/dynamic
CROSS_ENV_LLVM_BIN := $(abspath build/llvm/bin)
CROSS_ENV_TOOLS := $(abspath userland/packages/tools)

# The target triple of the configured architecture; empty for one that has
# no cross environment.
CROSS_ENV_TRIPLE := $(strip \
	$(if $(filter x86_64,$(ARCHITECTURE)),x86_64-unknown-zedbsd,\
	$(if $(filter i386,$(ARCHITECTURE)),i386-unknown-zedbsd,\
	$(if $(filter arm64,$(ARCHITECTURE)),aarch64-unknown-zedbsd,\
	$(if $(filter riscv64,$(ARCHITECTURE)),riscv64-unknown-zedbsd,\
	$(if $(filter armv7,$(ARCHITECTURE)),armv7-unknown-zedbsd-eabihf,))))))

# The shared libraries a program links against: the C library, and libutil
# (openpty) where the platform builds it.
CROSS_ENV_LINK_LIBS := libc.so \
	$(if $(filter x86_64 arm64 riscv64 armv7,$(ARCHITECTURE)),libutil.so)

# Each library is copied only when it changed, so that a rebuilt C library
# reaches the programs linked later and an unchanged one touches nothing.
.PHONY: cross-env
cross-env: sysroot
	@test -n '$(CROSS_ENV_TRIPLE)' || \
		{ echo 'cross-env: no cross environment for $(ARCHITECTURE)' >&2; exit 1; }
	@mkdir -p '$(CROSS_ENV_LINK_DIR)'
	@set -e; for library in $(CROSS_ENV_LINK_LIBS); do \
		if ! cmp -s '$(CROSS_ENV_DYNAMIC)/'"$$library" '$(CROSS_ENV_LINK_DIR)/'"$$library"; then \
			cp '$(CROSS_ENV_DYNAMIC)/'"$$library" '$(CROSS_ENV_LINK_DIR)/'"$$library"'.tmp'; \
			mv '$(CROSS_ENV_LINK_DIR)/'"$$library"'.tmp' '$(CROSS_ENV_LINK_DIR)/'"$$library"; \
		fi; \
	done
	'$(CROSS_ENV_TOOLS)/gen-cross-toolchain.sh' '$(CROSS_ENV_TRIPLE)' '$(CROSS_ENV_LLVM_BIN)' '$(CROSS_ENV_SYSROOT)' '$(CROSS_ENV_LINK_DIR)' '$(CROSS_ENV_DIR)'
	'$(CROSS_ENV_TOOLS)/gen-meson-cross.sh' '$(CROSS_ENV_TRIPLE)' '$(CROSS_ENV_DIR)'
