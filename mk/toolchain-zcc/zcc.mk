# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# zcc toolchain
#
# zedBSD's own C compiler and binary tools (userland/base/cc, ar, nm and
# strip), built as host programs with the host compiler and installed under
# build/zcc/bin.  They are cross tools: they run on the build host and make
# code for the target.  The userland uses them instead of LLVM when
# USERLAND_TOOLCHAIN is zcc.
#

ZCC_MK_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
REPO_ROOT ?= $(abspath $(ZCC_MK_DIR)/../..)

ZCC_DIR := $(REPO_ROOT)/build/zcc
ZCC_BIN := $(ZCC_DIR)/bin
ZEDBSD_TARGET_ZCC_BIN := $(ZCC_BIN)
HOST_CC ?= cc

ZCC_CC    := $(ZCC_BIN)/cc
ZCC_CPP   := $(ZCC_BIN)/cpp
ZCC_AS    := $(ZCC_BIN)/as
ZCC_LD    := $(ZCC_BIN)/ld
ZCC_AR    := $(ZCC_BIN)/ar
ZCC_NM    := $(ZCC_BIN)/nm
ZCC_RANLIB := $(ZCC_BIN)/ranlib
ZCC_STRIP := $(ZCC_BIN)/strip
ZCC_READELF := $(ZCC_BIN)/readelf
ZCC_OBJCOPY := $(ZCC_BIN)/objcopy
ZCC_OBJDUMP := $(ZCC_BIN)/objdump

# cc, cpp, as and ld come from one script that builds the compiler's
# sources in strict C89 and links the four programs.
ZCC_CC_SOURCES := $(wildcard $(REPO_ROOT)/userland/base/cc/*/*.c $(REPO_ROOT)/userland/base/cc/*/*.h)

# When one of the four programs has been removed, the stamp is always old.
ZCC_CC_PROGRAMS := $(addprefix $(ZCC_BIN)/,cc cpp as ld)
ZCC_CC_MISSING := $(filter-out $(wildcard $(ZCC_CC_PROGRAMS)),$(ZCC_CC_PROGRAMS))

.PHONY: zcc-force
zcc-force:

$(ZCC_DIR)/.cc-stamp: $(if $(ZCC_CC_MISSING),zcc-force) $(ZCC_CC_SOURCES) $(REPO_ROOT)/userland/base/cc/tests/manifest.txt $(REPO_ROOT)/userland/base/cc/tests/build-host-tools.sh
	@mkdir -p $(ZCC_BIN) $(ZCC_DIR)/cc-build
	sh $(REPO_ROOT)/userland/base/cc/tests/build-host-tools.sh $(ZCC_DIR)/cc-build > $(ZCC_DIR)/cc-build.log 2>&1 || { cat $(ZCC_DIR)/cc-build.log; exit 1; }
	@tail -n 1 $(ZCC_DIR)/cc-build.log | grep -q '^build-host-tools: PASS' || { cat $(ZCC_DIR)/cc-build.log; exit 1; }
	for t in cc cpp as ld; do cp $(ZCC_DIR)/cc-build/$$t $(ZCC_BIN)/$$t.tmp && mv -f $(ZCC_BIN)/$$t.tmp $(ZCC_BIN)/$$t || exit 1; done
	@touch $@

# ar, ranlib, nm, readelf, strip, objcopy and objdump are the userland's own programs, built for the host.
# The source lists below must be kept in step with the *_SOURCES lists in
# userland/base/<tool>/Makefile, with userland/base/common/command.c, which every
# program there is linked with, for the tools that call it.
ZCC_HOST_TOOLS := ar ranlib nm readelf strip objcopy objdump

ZCC_HOST_SRCS_ar := userland/base/ar/main.c userland/base/cc/lib/zc_args.c userland/base/common/command.c userland/base/common/archive.c userland/base/common/archive_index.c userland/base/common/elf_symbols.c
ZCC_HOST_SRCS_ranlib := userland/base/ranlib/main.c userland/base/common/archive.c userland/base/common/archive_index.c userland/base/common/elf_symbols.c
ZCC_HOST_SRCS_nm := userland/base/nm/main.c userland/base/common/command.c userland/base/common/archive.c userland/base/common/elf_symbols.c
ZCC_HOST_SRCS_readelf := userland/base/readelf/main.c userland/base/readelf/names.c userland/base/common/elf_file.c
ZCC_HOST_SRCS_strip := userland/base/strip/main.c userland/base/common/archive.c userland/base/common/archive_index.c userland/base/common/elf_strip.c userland/base/common/elf_symbols.c
ZCC_HOST_SRCS_objdump := userland/base/objdump/main.c userland/base/objdump/dis.c userland/base/objdump/dis-none.c userland/base/objdump/dis-x86_64.c userland/base/objdump/dis-x86_64-tables.c userland/base/objdump/dis-arm64.c userland/base/objdump/dis-arm64-tables.c userland/base/objdump/dis-riscv64.c userland/base/objdump/dis-riscv64-tables.c userland/base/readelf/names.c userland/base/common/elf_file.c
ZCC_HOST_SRCS_objcopy := userland/base/objcopy/main.c userland/base/objcopy/binary.c userland/base/objcopy/elf32.c userland/base/objcopy/rewrite.c userland/base/objcopy/pe.c userland/base/common/elf_file.c userland/base/common/elf_strip.c userland/base/common/elf_symbols.c

ZCC_HOST_CFLAGS := -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -O1 -Wall -Wextra -Werror -I$(REPO_ROOT) -include $(REPO_ROOT)/tests/host-getprogname.h

define ZCC_HOST_TOOL_RULE
$$(ZCC_BIN)/$(1): $$(addprefix $$(REPO_ROOT)/,$$(ZCC_HOST_SRCS_$(1))) $$(wildcard $$(REPO_ROOT)/userland/base/common/*.h) $$(wildcard $$(REPO_ROOT)/userland/base/$(1)/*.h)
	@mkdir -p $$(ZCC_BIN)
	$$(HOST_CC) $$(ZCC_HOST_CFLAGS) -o $$@.tmp $$(addprefix $$(REPO_ROOT)/,$$(ZCC_HOST_SRCS_$(1)))
	@mv -f $$@.tmp $$@
endef

$(foreach t,$(ZCC_HOST_TOOLS),$(eval $(call ZCC_HOST_TOOL_RULE,$(t))))

.PHONY: toolchain-zcc
toolchain-zcc: $(ZCC_DIR)/.cc-stamp $(addprefix $(ZCC_BIN)/,$(ZCC_HOST_TOOLS))

# The userland's commands, chosen by USERLAND_TOOLCHAIN.  The commands that
# build libc and the sysroot follow it too (sysroot.mk beside this file);
# the ones that build the kernel follow KERNEL_TOOLCHAIN (vmunix.mk).
USERLAND_AR_ARG :=
ifeq ($(USERLAND_TOOLCHAIN),zcc)
USERLAND_CC      := $(ZCC_CC)
USERLAND_AS      := $(ZCC_CC)
USERLAND_LD      := $(ZCC_LD)
USERLAND_AR      := $(ZCC_AR)
USERLAND_NM      := $(ZCC_NM)
USERLAND_STRIP   := $(ZCC_STRIP)
USERLAND_OBJCOPY := $(ZCC_OBJCOPY)
USERLAND_AR_ARG  := AR="$(ZCC_AR)"
USERLAND_READELF := $(ZCC_READELF)
USERLAND_OBJDUMP := $(ZCC_OBJDUMP)
USERLAND_RANLIB  := $(ZCC_RANLIB)
endif
