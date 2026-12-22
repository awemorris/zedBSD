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
# The ports tree (zedBSD-ports) uses these files.  Nothing makes this
# directory unless cross-env is named.
#

CROSS_ENV_BUILD := $(abspath $(BUILD))
CROSS_ENV_DIR := $(CROSS_ENV_BUILD)/cross
CROSS_ENV_LINK_DIR := $(CROSS_ENV_DIR)/lib
CROSS_ENV_SYSROOT := $(CROSS_ENV_BUILD)/sysroot
CROSS_ENV_DYNAMIC := $(CROSS_ENV_BUILD)/dynamic
CROSS_ENV_LLVM_BIN := $(abspath build/llvm/bin)
CROSS_ENV_TOOLS := $(abspath mk/tools)

# The platform's architecture, from its defaults.mk (the top-level build
# does not include it); the configured ARCHITECTURE when it names none.
CROSS_ENV_ARCHITECTURE := $(or $(shell sed -n 's/^override ARCHITECTURE *:= *//p' \
	mk/platform-$(PLATFORM)/defaults.mk 2>/dev/null),$(ARCHITECTURE))

# The target triple of the configured architecture; empty for one that has
# no cross environment.
CROSS_ENV_TRIPLE := $(strip \
	$(if $(filter x86_64,$(CROSS_ENV_ARCHITECTURE)),x86_64-unknown-zedbsd,\
	$(if $(filter i386,$(CROSS_ENV_ARCHITECTURE)),i386-unknown-zedbsd,\
	$(if $(filter arm64,$(CROSS_ENV_ARCHITECTURE)),aarch64-unknown-zedbsd,\
	$(if $(filter riscv64,$(CROSS_ENV_ARCHITECTURE)),riscv64-unknown-zedbsd,\
	$(if $(filter armv7,$(CROSS_ENV_ARCHITECTURE)),armv7-unknown-zedbsd-eabihf,))))))

# The CPU level and floating-point model the platform's C library and programs
# are built for: what its defaults.mk gives the cc driver, without that
# driver's --target (the wrappers pass the triple in clang's form).
CROSS_ENV_MACHINE_FLAGS := $(strip $(shell sed -n 's/^ZCC_DEFAULT_TARGET_FLAGS *:= *//p' \
	mk/platform-$(PLATFORM)/defaults.mk 2>/dev/null | sed 's/--target  *[^ ]*//'))

# The shared libraries a program links against: the C library, and libutil
# (openpty) where the platform builds it.
CROSS_ENV_LINK_LIBS := libc.so \
	$(if $(filter x86_64 arm64 riscv64 armv7,$(CROSS_ENV_ARCHITECTURE)),libutil.so)

# What says the entry points are current: one stamp for the compiler wrappers
# and files, and one for the Meson files, which are written after them.
CROSS_ENV_GEN_CROSS := $(CROSS_ENV_TOOLS)/gen-cross-toolchain.sh
CROSS_ENV_GEN_MESON := $(CROSS_ENV_TOOLS)/gen-meson-cross.sh
CROSS_ENV_STAMP := $(CROSS_ENV_DIR)/.zedbsd-cross-toolchain
CROSS_ENV_MESON_STAMP := $(CROSS_ENV_DIR)/.zedbsd-meson-cross

# The sysroot is made by a make of its own, so its stamp is only current to
# this make once that has run.  cross-env therefore makes the sysroot first
# and then asks a new make for the stamps, which reads the stamp of the
# sysroot as it is by then.
.PHONY: cross-env cross-env-stamps
cross-env: sysroot
	@$(MAKE) --no-print-directory cross-env-stamps

cross-env-stamps: $(CROSS_ENV_MESON_STAMP)
	@:

# Each library is copied when its source is newer, so that a rebuilt C
# library reaches the programs linked later; it is an order-only prerequisite
# of the entry points because a new C library does not make them again.
$(CROSS_ENV_LINK_DIR)/%.so: $(CROSS_ENV_DYNAMIC)/%.so
	@mkdir -p '$(CROSS_ENV_LINK_DIR)'
	cp '$<' '$@.tmp'
	@mv '$@.tmp' '$@'

$(CROSS_ENV_STAMP): $(CROSS_ENV_GEN_CROSS) $(wildcard mk/platform-$(PLATFORM)/defaults.mk) \
	$(CROSS_ENV_SYSROOT)/.zedbsd-sysroot-complete \
	| $(addprefix $(CROSS_ENV_LINK_DIR)/,$(CROSS_ENV_LINK_LIBS))
	@test -n '$(CROSS_ENV_TRIPLE)' || \
		{ echo 'cross-env: no cross environment for $(CROSS_ENV_ARCHITECTURE)' >&2; exit 1; }
	'$(CROSS_ENV_GEN_CROSS)' '$(CROSS_ENV_TRIPLE)' '$(CROSS_ENV_LLVM_BIN)' '$(CROSS_ENV_SYSROOT)' '$(CROSS_ENV_LINK_DIR)' '$(CROSS_ENV_DIR)' '$(CROSS_ENV_MACHINE_FLAGS)'
	@touch '$@'

$(CROSS_ENV_MESON_STAMP): $(CROSS_ENV_STAMP) $(CROSS_ENV_GEN_MESON)
	'$(CROSS_ENV_GEN_MESON)' '$(CROSS_ENV_TRIPLE)' '$(CROSS_ENV_DIR)'
	@touch '$@'
