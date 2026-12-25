# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Noct language runtime package for zedBSD.
#

NOCT_DIR := $(dir $(lastword $(MAKEFILE_LIST)))
include $(NOCT_DIR)version.mk
include $(NOCT_DIR)../package.mk
include $(NOCT_DIR)../../../mk/build-jobs.mk

REPO_ROOT ?= $(abspath $(NOCT_DIR)../..)
BUILD ?= $(REPO_ROOT)/build/$(PLATFORM)

ARCH ?= $(strip \
	$(if $(filter i386 pc9821 pc9801ns,$(PLATFORM)),i386,\
	$(if $(filter arm64 rpi4 rpi5,$(PLATFORM)),arm64,\
	$(if $(filter riscv64 vf2 mp1,$(PLATFORM)),riscv64,\
	$(if $(filter ppc32 macppc32,$(PLATFORM)),ppc32,\
	x86_64)))))

ZEDBSD_LLVM_BIN ?= $(REPO_ROOT)/build/llvm/bin
CLANG ?= $(ZEDBSD_LLVM_BIN)/clang

ifeq ($(origin CC),default)
CC := $(CLANG)
endif
CC ?= $(CLANG)

TARGET_TRIPLE ?= $(strip \
	$(if $(filter i386,$(ARCH)),i386-unknown-zedbsd,\
	$(if $(filter arm64,$(ARCH)),aarch64-unknown-zedbsd,\
	$(if $(filter riscv64,$(ARCH)),riscv64-unknown-zedbsd,\
	$(if $(filter ppc32,$(ARCH)),powerpc-unknown-zedbsd,\
	x86_64-unknown-zedbsd)))))

CFLAGS ?= --target=$(TARGET_TRIPLE) --sysroot=$(BUILD)/sysroot
CPPFLAGS ?= -D__ZEDBSD__

NOCT_CPPFLAGS := \
	-I$(REPO_ROOT)/include \
	-I$(REPO_ROOT)/src \
	-I$(REPO_ROOT) \
	-isystem $(BUILD)/sysroot/usr/include \
	$(CPPFLAGS)
NOCT_CFLAGS := $(filter-out -Werror -fno-pic -fno-pie,$(CFLAGS)) -fPIE

NOCT_JIT := ON

# What builds the program: cmake, or native (native.mk beside this file,
# which needs only make, cc and ar) on a system without cmake.  Both make the
# same program, each in a directory of its own.
NOCT_BUILDER ?= $(if $(shell command -v cmake 2>/dev/null),cmake,native)
$(if $(filter cmake native,$(NOCT_BUILDER)),,$(error NOCT_BUILDER must be cmake or native))

# The archiver of the native build: the one the caller names, or the tree's.
NOCT_AR := $(if $(filter command line,$(origin AR)),$(AR),$(ZEDBSD_LLVM_BIN)/llvm-ar)

NOCT_SRC := $(abspath $(NOCT_DIR)noct)
NOCT_NATIVE_MK := $(abspath $(NOCT_DIR)native.mk)
NOCT_BUILD_DIR := $(BUILD)/packages/noct/build-$(if $(filter native,$(NOCT_BUILDER)),native,zedbsd)-$(ARCH)
NOCT_ARTIFACT := $(NOCT_BUILD_DIR)/noct

# The files the program is compiled from: it is made again when one of them
# changes, and the top-level build runs this make again (package.mk).
NOCT_SOURCES := $(wildcard $(NOCT_SRC)/src/*/*.c $(NOCT_SRC)/src/*/*.h $(NOCT_SRC)/src/*/*.def \
	$(NOCT_SRC)/include/*/*.h)
STANDALONE_INPUTS += $(NOCT_SOURCES)

NOCT_BIN := $(BUILD)/usr/bin/noct
NOCT_MAN := $(BUILD)/share/man/man1/noct.1

# The message catalogs go to the directory the C library reads by default,
# which the program is built to bind its text domain to.
NOCT_LOCALEDIR := /usr/share/locale
NOCT_LOCALE_DATA := $(foreach mo,$(sort $(wildcard $(NOCT_SRC)/locale/*/LC_MESSAGES/libnoct.mo)),\
	$(NOCT_LOCALEDIR)$(patsubst $(NOCT_SRC)/locale%,%,$(mo))=$(mo))

$(eval $(call USERLAND_PACKAGE,noct,noct,*,n,package,,y,base,base/noct,desktop/libegl desktop/libglesv2,0755,custom,$(NOCT_LOCALE_DATA)))

# The program and its page, which the rules below put in the build directory.
STANDALONE_ROOT_FILES += \
	/usr/bin/noct:0755:usr/bin/noct \
	/usr/share/man/man1/noct.1:0644:share/man/man1/noct.1

PACKAGE_INPUTS += $(NOCT_BIN) $(NOCT_MAN)
PACKAGE_FILES += \
	--file /usr/bin/noct=$(NOCT_BIN) \
	--mode /usr/bin/noct=0755 \
	--file /usr/share/man/man1/noct.1=$(NOCT_MAN) \
	--mode /usr/share/man/man1/noct.1=0644

# The package's own target, which package.mk adds to build for a custom package.
.PHONY: noct
noct: $(NOCT_BIN) $(NOCT_MAN)

patch:
	@:

# The native build: native.mk holds the sources and the definitions that the
# options below give CMake, and takes the compile flags from here.
ifeq ($(NOCT_BUILDER),native)
$(NOCT_ARTIFACT): $(NOCT_SOURCES) $(NOCT_NATIVE_MK) $(NOCT_DIR)Makefile $(NOCT_DIR)version.mk
	@mkdir -p $(BUILD)/dynamic
	@test -f $(BUILD)/dynamic/libEGL.so || $(MAKE) -C $(REPO_ROOT)/userland/desktop/libegl
	@test -f $(BUILD)/dynamic/libGLESv2.so || $(MAKE) -C $(REPO_ROOT)/userland/desktop/libglesv2
	@rm -rf $(NOCT_BUILD_DIR)
	@mkdir -p $(NOCT_BUILD_DIR)
	$(MAKE) -f $(NOCT_NATIVE_MK) \
		O="$(NOCT_BUILD_DIR)" \
		CC="$(CC)" \
		AR="$(NOCT_AR)" \
		NOCT_OPT= \
		CFLAGS="$(strip $(NOCT_CPPFLAGS) $(NOCT_CFLAGS) -nostdinc)" \
		LDFLAGS="$(strip $(NOCT_CPPFLAGS) $(NOCT_CFLAGS)) -L$(BUILD)/dynamic"
endif

ifeq ($(NOCT_BUILDER),cmake)
$(NOCT_ARTIFACT): $(NOCT_SOURCES) $(NOCT_SRC)/CMakeLists.txt $(NOCT_DIR)Makefile $(NOCT_DIR)version.mk
	@mkdir -p $(BUILD)/dynamic
	@test -f $(BUILD)/dynamic/libEGL.so || $(MAKE) -C $(REPO_ROOT)/userland/desktop/libegl
	@test -f $(BUILD)/dynamic/libGLESv2.so || $(MAKE) -C $(REPO_ROOT)/userland/desktop/libglesv2
	@rm -rf $(NOCT_BUILD_DIR)
	@mkdir -p $(NOCT_BUILD_DIR)
	cd $(NOCT_SRC) && \
		CC="$(CC)" \
		CFLAGS="$(strip $(NOCT_CPPFLAGS) $(NOCT_CFLAGS))" \
		CPPFLAGS="$(NOCT_CPPFLAGS)" \
		ZEDBSD_SOURCE_DIR=$(REPO_ROOT) \
		ZEDBSD_SYSROOT=$(BUILD)/sysroot \
		ZEDBSD_LLVM_BIN=$(ZEDBSD_LLVM_BIN) \
		ZEDBSD_DYNAMIC_DIR=$(BUILD)/dynamic \
		cmake -B $(NOCT_BUILD_DIR) \
			-DCMAKE_C_COMPILER="$(CC)" \
			-DCMAKE_ASM_COMPILER="$(CC)" \
			$(if $(filter command line,$(origin AR)),-DCMAKE_AR="$(AR)" -DCMAKE_RANLIB="$(RANLIB)") \
			-DCMAKE_C_FLAGS="$(strip $(NOCT_CPPFLAGS) $(NOCT_CFLAGS))" \
			-DCMAKE_ASM_FLAGS="$(strip $(NOCT_CPPFLAGS) $(NOCT_CFLAGS))" \
			-DCMAKE_EXE_LINKER_FLAGS="-L$(BUILD)/dynamic" \
			-DCMAKE_SHARED_LINKER_FLAGS="-L$(BUILD)/dynamic" \
			-DCMAKE_MODULE_LINKER_FLAGS="-L$(BUILD)/dynamic" \
			-DCMAKE_SYSROOT=$(BUILD)/sysroot \
			-DCMAKE_FIND_ROOT_PATH=$(BUILD)/sysroot \
			-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
			-DCMAKE_INSTALL_LOCALEDIR=$(NOCT_LOCALEDIR) \
			-DNOCT_TARGET_ZEDBSD=ON \
			-DNOCT_ENABLE_INSTALL=ON \
			-DNOCT_ENABLE_STATIC=ON \
			-DNOCT_ENABLE_SHARED=OFF \
			-DNOCT_ENABLE_JIT=$(NOCT_JIT) \
			-DNOCT_ENABLE_OPTIMIZER=ON \
			-DNOCT_ENABLE_MULTITHREAD=ON \
			-DNOCT_ENABLE_ACCEL=ON \
			-DNOCT_ENABLE_CLI=ON \
			-DNOCT_ENABLE_REPL=ON \
			-DNOCT_ENABLE_BCBACKEND=ON \
			-DNOCT_ENABLE_CBACKEND=ON \
			-DNOCT_ENABLE_ELBACKEND=ON \
			-DNOCT_ENABLE_SCMBACKEND=ON \
			-DNOCT_ENABLE_I18N=ON \
			-DNOCT_ENABLE_I18N_LIBINTL=ON \
			-DNOCT_VERSION=$(ZEDBSD_NOCT_VERSION) \
			-DNOCT_ENABLE_API=ON \
			-DNOCT_ENABLE_API_SYSTEM=ON \
			-DNOCT_ENABLE_API_CONSOLE=ON \
			-DNOCT_ENABLE_API_FILE=ON \
			-DNOCT_ENABLE_API_THREAD=ON \
			-DNOCT_ENABLE_API_HTTPSERVER=ON \
			-DNOCT_ENABLE_API_TERM=ON \
			-DNOCT_ENABLE_API_BEUI=ON \
			-DNOCT_ENABLE_API_PROCESS=ON
	cd $(NOCT_SRC) && \
		cmake --build $(NOCT_BUILD_DIR) --parallel $(BUILD_JOBS)
endif

$(NOCT_BIN): $(NOCT_ARTIFACT)
	@mkdir -p $(dir $@)
	cp -f $< $@
	chmod 0755 $@

$(NOCT_MAN): $(NOCT_SRC)/resources/man/noct.1.man $(PATCH_STAMP)
	@mkdir -p $(dir $@)
	cp -f $(NOCT_SRC)/resources/man/noct.1.man $@
	chmod 0644 $@
