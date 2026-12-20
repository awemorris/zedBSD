# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include mk/libc.mk

#
# zedBSD libc Makefile (64-bit PowerPC Mac, the ELFv2 ABI)
#
# The 970's vector unit (AltiVec) is not used: the kernel does not keep
# its registers across a switch, so user code is built without it.
#

PLATFORM_MACPPC64_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
REPO_ROOT           ?= $(abspath $(PLATFORM_MACPPC64_DIR)/../..)

LIBC_OUT_DIR := $(BUILD)/libc
LIBC_OBJ_DIR := $(BUILD)/libc/obj

# Static flags
MACPPC64_LIBC_STATIC_CFLAGS := \
	--target=powerpc64-unknown-zedbsd \
	-mcpu=970 \
	-mno-altivec \
	-DHAL_ARCH_PPC64 \
	-DKERN_USER_ABI_PPC64 -DKERN_USER_ABI_LP64 \
	-DZEDBSD_STATIC_TLS \
	-nostdinc \
	-Iinclude/libc \
	-Iinclude \
	-Isrc -I. \
	-ffreestanding \
	-fno-builtin \
	-fno-pic \
	-fno-pie \
	-fno-stack-protector \
	-fno-asynchronous-unwind-tables \
	-fno-unwind-tables \
	-fno-common \
	-fno-strict-aliasing \
	-ffunction-sections \
	-fdata-sections \
	-Os \
	-Wall \
	-Wextra \
	-Werror

# Dynamic flags (shared library)
MACPPC64_LIBC_DYNAMIC_CFLAGS := \
	--target=powerpc64-unknown-zedbsd \
	-mcpu=970 \
	-mno-altivec \
	-DHAL_ARCH_PPC64 -DKERN_USER_ABI_PPC64 -DKERN_USER_ABI_LP64 -DKERN_DYNAMIC_LIBC \
	-nostdinc -Iinclude/libc -Iinclude -Isrc -I. \
	-ffreestanding -fPIC -fno-builtin \
	-fno-stack-protector -fno-asynchronous-unwind-tables \
	-fno-unwind-tables -ftls-model=global-dynamic \
	-ffunction-sections -fdata-sections -Os -Wall -Wextra -Werror

COMPILER_RT_SOURCES := \
	src/libc/softfloat.c \
	src/libc/compiler-runtime.c \
	$(LIBM_SOURCES) \
	src/libc/float-parse.c

LLVM_BUILTIN_NAMES := \
	atomic.c \
	absvdi2.c absvsi2.c absvti2.c \
	addvdi3.c addvsi3.c addvti3.c \
	ashldi3.c ashlti3.c ashrdi3.c ashrti3.c \
	bswapdi2.c bswapsi2.c clzdi2.c clzsi2.c clzti2.c \
	cmpdi2.c cmpti2.c ctzdi2.c ctzsi2.c ctzti2.c \
	divdi3.c divmoddi4.c divmodsi4.c divmodti4.c divsi3.c divti3.c \
	ffsdi2.c ffssi2.c ffsti2.c int_util.c lshrdi3.c lshrti3.c \
	moddi3.c modsi3.c modti3.c \
	muldi3.c mulodi4.c mulosi4.c muloti4.c multi3.c \
	mulvdi3.c mulvsi3.c mulvti3.c \
	negdi2.c negti2.c negvdi2.c negvsi2.c negvti2.c \
	paritydi2.c paritysi2.c parityti2.c \
	popcountdi2.c popcountsi2.c popcountti2.c \
	subvdi3.c subvsi3.c subvti3.c ucmpdi2.c ucmpti2.c \
	udivdi3.c udivmoddi4.c udivmodsi4.c udivmodti4.c \
	udivsi3.c udivti3.c umoddi3.c umodsi3.c umodti3.c \
	clear_cache.c

LLVM_BUILTIN_DIR := $(REPO_ROOT)/build/llvm-source/compiler-rt/lib/builtins

CRT0_SRC := src/libc/crt/crt0-ppc64.S
CRT1_SRC := src/libc/crt/crt1-ppc64.S

#
# Static libc objects & library
#
LIBC_STATIC_C_OBJS := $(patsubst %.c,$(LIBC_OBJ_DIR)/static/%.o,$(LIBC_SOURCES) $(LIBM_SOURCES))
$(LIBC_STATIC_C_OBJS): $(LIBC_OBJ_DIR)/static/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(MACPPC64_LIBC_STATIC_CFLAGS) -c $< -o $@

$(LIBC_OBJ_DIR)/static/src/libc/setjmp-ppc64.o: src/libc/setjmp-ppc64.S
	@mkdir -p $(dir $@)
	$(CC) $(MACPPC64_LIBC_STATIC_CFLAGS) -D_ASM_SRC_ -c $< -o $@

LIBC_STATIC_OBJS := $(LIBC_STATIC_C_OBJS) $(LIBC_OBJ_DIR)/static/src/libc/setjmp-ppc64.o

$(LIBC_OUT_DIR)/libc.a: $(LIBC_STATIC_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(AR) rcsD $@ $^

$(LIBC_OUT_DIR)/libc.o: $(LIBC_OUT_DIR)/libc.a
	@mkdir -p $(dir $@)
	$(LD) -r --whole-archive $< --no-whole-archive -o $@

#
# Dynamic libc objects & shared library
#
# The compiler's runtime routines the 32-bit PowerPC needs are carried in
# libc.so here too, so its mathematical functions and the programs link
# the same way.
LIBC_DYNAMIC_OBJS := $(patsubst %.c,$(LIBC_OBJ_DIR)/dynamic/%.o,$(LIBC_SOURCES) $(LIBM_SOURCES) src/libc/compiler-runtime.c) \
	$(LIBC_OBJ_DIR)/dynamic/syscall.o $(LIBC_OBJ_DIR)/dynamic/src/libc/setjmp-ppc64.o

$(LIBC_OBJ_DIR)/dynamic/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(MACPPC64_LIBC_DYNAMIC_CFLAGS) -c $< -o $@

$(LIBC_OBJ_DIR)/dynamic/syscall.o: src/libc/syscall-ppc64.S
	@mkdir -p $(dir $@)
	$(CC) $(MACPPC64_LIBC_DYNAMIC_CFLAGS) -c $< -o $@

$(LIBC_OBJ_DIR)/dynamic/src/libc/setjmp-ppc64.o: src/libc/setjmp-ppc64.S
	@mkdir -p $(dir $@)
	$(CC) $(MACPPC64_LIBC_DYNAMIC_CFLAGS) -D_ASM_SRC_ -c $< -o $@

$(LIBC_OUT_DIR)/libc.so: $(LIBC_DYNAMIC_OBJS) src/libc/interpose.list
	@mkdir -p $(dir $@)
	$(LD) -m elf64ppc -shared -soname libc.so --hash-style=both -Bsymbolic-functions --export-dynamic-symbol-list=src/libc/interpose.list -z now -z relro -z separate-code -z stack-size=0x100000 $(LIBC_DYNAMIC_OBJS) -o $@

#
# libm, libpthread, libdl, librt and libxnet
#
# The mathematical functions, the threads, the dynamic loading, the real-time
# functions and the sockets are part of the C library: libc.a and libc.so
# carry them.  These libraries are empty archives, so that a link that asks
# for -lm, -lpthread, -ldl, -lrt or -lxnet, as the c17 utility accepts and
# programs and packages written for other systems do, is answered by the C
# library and needs nothing more at run time.  They are made again whenever
# libc.a is, so that a build directory never keeps an older one.
LIBC_EMPTY_ARCHIVES := $(addprefix $(LIBC_OUT_DIR)/,$(LIBC_EMPTY_ARCHIVE_NAMES))
$(LIBC_EMPTY_ARCHIVES): $(LIBC_OUT_DIR)/libc.a
	@mkdir -p $(dir $@)
	@rm -f $@
	$(AR) rcsD $@

#
# Static & dynamic libutil
#
LIBUTIL_STATIC_OBJS := $(LIBC_OBJ_DIR)/static/src/libc/libutil.o
$(LIBUTIL_STATIC_OBJS): src/libc/libutil.c
	@mkdir -p $(dir $@)
	$(CC) $(MACPPC64_LIBC_STATIC_CFLAGS) -c $< -o $@

$(LIBC_OUT_DIR)/libutil.a: $(LIBUTIL_STATIC_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(AR) rcsD $@ $^

LIBUTIL_DYNAMIC_OBJS := $(LIBC_OBJ_DIR)/dynamic/src/libc/libutil.o
$(LIBUTIL_DYNAMIC_OBJS): src/libc/libutil.c
	@mkdir -p $(dir $@)
	$(CC) $(MACPPC64_LIBC_DYNAMIC_CFLAGS) -c $< -o $@

$(LIBC_OUT_DIR)/libutil.so: $(LIBUTIL_DYNAMIC_OBJS)
	@mkdir -p $(dir $@)
	$(LD) -m elf64ppc -shared -soname libutil.so --hash-style=both -z now -z relro -z separate-code $(LIBUTIL_DYNAMIC_OBJS) -o $@

#
# Compiler runtime & LLVM builtins
#
COMPILER_RT_OBJS := $(patsubst %.c,$(LIBC_OBJ_DIR)/compiler-rt/%.o,$(COMPILER_RT_SOURCES))
$(COMPILER_RT_OBJS): $(LIBC_OBJ_DIR)/compiler-rt/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(MACPPC64_LIBC_STATIC_CFLAGS) -mlong-double-64 -c $< -o $@

$(LIBC_OUT_DIR)/libzedbsd-compiler-rt.a: $(COMPILER_RT_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(AR) rcsD $@ $^

$(LIBC_OUT_DIR)/libzedbsd-compiler-rt.o: $(LIBC_OUT_DIR)/libzedbsd-compiler-rt.a
	@mkdir -p $(dir $@)
	$(LD) -r --whole-archive $< --no-whole-archive -o $@

BUILTIN_OBJS := $(patsubst %.c,$(LIBC_OBJ_DIR)/builtins/%.o,$(LLVM_BUILTIN_NAMES))
$(BUILTIN_OBJS): $(LIBC_OBJ_DIR)/builtins/%.o: $(LLVM_BUILTIN_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(MACPPC64_LIBC_STATIC_CFLAGS) -Wno-unused-parameter -I$(LLVM_BUILTIN_DIR) -c $< -o $@

$(LIBC_OUT_DIR)/libclang_rt.builtins.a: $(BUILTIN_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(AR) rcsD $@ $^

#
# CRT objects
#
$(LIBC_OUT_DIR)/crt0.o: $(CRT0_SRC)
	@mkdir -p $(dir $@)
	$(CC) --target=powerpc64-unknown-zedbsd -nostdinc -Iinclude -DHAL_ARCH_PPC64 -DKERN_USER_ABI_PPC64 -DKERN_USER_ABI_LP64 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -c $< -o $@

$(LIBC_OUT_DIR)/crt1.o: $(CRT1_SRC)
	@mkdir -p $(dir $@)
	$(CC) --target=powerpc64-unknown-zedbsd -nostdinc -Iinclude -DHAL_ARCH_PPC64 -DKERN_USER_ABI_PPC64 -DKERN_USER_ABI_LP64 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -c $< -o $@

#
# Dynamic linker (ld.so)
#
$(LIBC_OBJ_DIR)/dynamic/src/rtld/entry.o: src/rtld/entry-ppc64.S
	@mkdir -p $(dir $@)
	$(CC) --target=powerpc64-unknown-zedbsd -mcpu=970 -fPIC -c $< -o $@

$(LIBC_OBJ_DIR)/dynamic/src/rtld/rtld.o: src/rtld/rtld.c
	@mkdir -p $(dir $@)
	$(CC) $(MACPPC64_LIBC_DYNAMIC_CFLAGS) -DKERN_DYNAMIC_LIBC -c $< -o $@

$(LIBC_OBJ_DIR)/dynamic/src/rtld/string.o: src/rtld/string.c
	@mkdir -p $(dir $@)
	$(CC) $(MACPPC64_LIBC_DYNAMIC_CFLAGS) -DKERN_DYNAMIC_LIBC -c $< -o $@

$(LIBC_OUT_DIR)/ld.so: $(LIBC_OBJ_DIR)/dynamic/src/rtld/entry.o \
	$(LIBC_OBJ_DIR)/dynamic/src/rtld/rtld.o \
	$(LIBC_OBJ_DIR)/dynamic/src/rtld/string.o
	@mkdir -p $(dir $@)
	$(LD) -m elf64ppc -shared -Bsymbolic -e _rtld_start --hash-style=sysv -z now -z relro -z separate-code $^ -o $@

LIBC_ALL_TARGETS := \
	$(LIBC_OUT_DIR)/libc.a \
	$(LIBC_OUT_DIR)/libc.so \
	$(LIBC_EMPTY_ARCHIVES) \
	$(LIBC_OUT_DIR)/libutil.a \
	$(LIBC_OUT_DIR)/libutil.so \
	$(LIBC_OUT_DIR)/ld.so \
	$(LIBC_OUT_DIR)/libc.o \
	$(LIBC_OUT_DIR)/crt0.o \
	$(LIBC_OUT_DIR)/crt1.o \
	$(LIBC_OUT_DIR)/libzedbsd-compiler-rt.a \
	$(LIBC_OUT_DIR)/libzedbsd-compiler-rt.o \
	$(LIBC_OUT_DIR)/libclang_rt.builtins.a

.PHONY: libc-platform
libc-platform: $(LIBC_ALL_TARGETS)
