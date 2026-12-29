# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include mk/libc.mk

PLATFORM_VF2_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
REPO_ROOT         ?= $(abspath $(PLATFORM_VF2_DIR)/../..)

include $(REPO_ROOT)/mk/libc.mk
include $(REPO_ROOT)/mk/build-jobs.mk

LIBC_OUT_DIR := $(BUILD)/libc
LIBC_OBJ_DIR := $(BUILD)/libc/obj

# Static flags
LIBC_STATIC_CFLAGS := \
	--target=riscv64-unknown-zedbsd \
	-march=rv64gc \
	-mabi=lp64d \
	-mno-relax \
	-DHAL_ARCH_RISCV64 \
	-DKERN_USER_ABI_RISCV64 \
	-DKERN_USER_ABI_LP64 \
	-DZEDBSD_STATIC_TLS \
	-nostdinc \
	-Iinclude/libc \
	-Iinclude \
	-Isrc \
	-I. \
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
LIBC_DYNAMIC_CFLAGS := \
	--target=riscv64-unknown-zedbsd \
	-march=rv64gc \
	-mabi=lp64d \
	-mno-relax \
	-DHAL_ARCH_RISCV64 \
	-DKERN_USER_ABI_RISCV64 \
	-DKERN_USER_ABI_LP64 \
	-DKERN_DYNAMIC_LIBC \
	-nostdinc \
	-Iinclude/libc \
	-Iinclude \
	-Isrc -I. \
	-ffreestanding \
	-fPIC \
	-fno-builtin \
	-fno-stack-protector \
	-fno-asynchronous-unwind-tables \
	-fno-unwind-tables \
	-ftls-model=global-dynamic \
	-mtls-dialect=trad \
	-ffunction-sections \
	-fdata-sections \
	-Os \
	-Wall \
	-Wextra \
	-Werror

COMPILER_RT_SOURCES := \
	src/libc/softfloat.c \
	src/libc/compiler-runtime.c \
	src/libc/softfloat128.c \
	src/libc/compiler-runtime128.c \
	$(LIBM_SOURCES) \
	src/libc/fpformat.c \
	src/libc/float-parse.c

# The compiler runtime: the integer functions use no floating-point register
# (a kernel may link them), the others carry the conversions, the complex
# arithmetic and the powers.
# The instruction cache function is part of the integer group: it uses no floating-point
# register either.
RT_INT_SOURCES := \
	src/libc/rt/rt-helpers.c \
	src/libc/rt/rt-int32.c \
	src/libc/rt/rt-int64.c \
	src/libc/rt/rt-int64-div.c \
	src/libc/rt/rt-int128.c \
	src/libc/rt/rt-trapv.c \
	src/libc/rt/rt-cache-riscv64.c

RT_FP_SOURCES := \
	src/libc/rt/rt-conv-helpers.c \
	src/libc/rt/rt-conv.c \
	src/libc/rt/rt-conv-tf.c \
	src/libc/rt/rt-complex.c \
	src/libc/rt/rt-complex-tf.c \
	src/libc/rt/rt-powi.c \
	src/libc/rt/rt-powi-tf.c

CRT0_SRC := src/libc/crt/crt0-riscv64.S
CRT1_SRC := src/libc/crt/crt1-riscv64.S

#
# Static libc objects & library
#
LIBC_STATIC_C_OBJS := $(patsubst %.c,$(LIBC_OBJ_DIR)/static/%.o,$(LIBC_SOURCES) $(LIBM_SOURCES))
LIBM_STATIC_OBJS := $(patsubst %.c,$(LIBC_OBJ_DIR)/static/%.o,$(LIBM_SOURCES))
$(LIBM_STATIC_OBJS): LIBC_STATIC_CFLAGS += $(LIBM_FP_CFLAGS)
$(LIBC_STATIC_C_OBJS): $(LIBC_OBJ_DIR)/static/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_STATIC_CFLAGS) -c $< -o $@

$(LIBC_OBJ_DIR)/static/src/libc/setjmp-riscv64.o: src/libc/setjmp-riscv64.S
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_STATIC_CFLAGS) -D_ASM_SRC_ -c $< -o $@

LIBC_STATIC_OBJS := $(LIBC_STATIC_C_OBJS) $(LIBC_OBJ_DIR)/static/src/libc/setjmp-riscv64.o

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
# long double is IEEE binary128 here and its arithmetic is in software, so
# libc.so also carries those routines for its mathematical functions and
# the programs.
LIBC_DYNAMIC_C_OBJS := $(patsubst %.c,$(LIBC_OBJ_DIR)/dynamic/%.o,$(LIBC_SOURCES) $(LIBM_SOURCES) \
	src/libc/softfloat128.c src/libc/compiler-runtime128.c)
LIBM_DYNAMIC_OBJS := $(patsubst %.c,$(LIBC_OBJ_DIR)/dynamic/%.o,$(LIBM_SOURCES))
$(LIBM_DYNAMIC_OBJS): LIBC_DYNAMIC_CFLAGS += $(LIBM_FP_CFLAGS)
$(LIBC_DYNAMIC_C_OBJS): $(LIBC_OBJ_DIR)/dynamic/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_DYNAMIC_CFLAGS) -c $< -o $@

$(LIBC_OBJ_DIR)/dynamic/src/libc/syscall.o: src/libc/syscall-riscv64.S
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_DYNAMIC_CFLAGS) -c $< -o $@

$(LIBC_OBJ_DIR)/dynamic/src/libc/setjmp-riscv64.o: src/libc/setjmp-riscv64.S
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_DYNAMIC_CFLAGS) -D_ASM_SRC_ -c $< -o $@

LIBC_DYNAMIC_OBJS := $(LIBC_DYNAMIC_C_OBJS) \
	$(LIBC_OBJ_DIR)/dynamic/src/libc/syscall.o \
	$(LIBC_OBJ_DIR)/dynamic/src/libc/setjmp-riscv64.o

$(LIBC_OUT_DIR)/libc.so: $(LIBC_DYNAMIC_OBJS) src/libc/interpose.list
	@mkdir -p $(dir $@)
	$(LD) -m elf64lriscv -shared -soname libc.so --hash-style=both -Bsymbolic-functions --export-dynamic-symbol-list=src/libc/interpose.list -z now -z relro -z separate-code -z max-page-size=4096 -z stack-size=0x100000 $(LIBC_DYNAMIC_OBJS) -o $@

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
	$(CC) $(LIBC_STATIC_CFLAGS) -c $< -o $@

$(LIBC_OUT_DIR)/libutil.a: $(LIBUTIL_STATIC_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(AR) rcsD $@ $^

LIBUTIL_DYNAMIC_OBJS := $(LIBC_OBJ_DIR)/dynamic/src/libc/libutil.o
$(LIBUTIL_DYNAMIC_OBJS): src/libc/libutil.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_DYNAMIC_CFLAGS) -c $< -o $@

$(LIBC_OUT_DIR)/libutil.so: $(LIBUTIL_DYNAMIC_OBJS)
	@mkdir -p $(dir $@)
	$(LD) -m elf64lriscv -shared -soname libutil.so --hash-style=both -z now -z relro -z separate-code -z max-page-size=4096 $(LIBUTIL_DYNAMIC_OBJS) -o $@

#
# Compiler runtime & LLVM builtins
#
COMPILER_RT_OBJS := $(patsubst %.c,$(LIBC_OBJ_DIR)/compiler-rt/%.o,$(COMPILER_RT_SOURCES))
LIBM_COMPILER_RT_OBJS := $(patsubst %.c,$(LIBC_OBJ_DIR)/compiler-rt/%.o,$(filter $(LIBM_SOURCES),$(COMPILER_RT_SOURCES)))
$(LIBM_COMPILER_RT_OBJS): LIBC_STATIC_CFLAGS += $(LIBM_FP_CFLAGS)
$(COMPILER_RT_OBJS): $(LIBC_OBJ_DIR)/compiler-rt/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_STATIC_CFLAGS) -c $< -o $@

$(LIBC_OUT_DIR)/libzedbsd-compiler-rt.a: $(COMPILER_RT_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(AR) rcsD $@ $^

$(LIBC_OUT_DIR)/libzedbsd-compiler-rt.o: $(LIBC_OUT_DIR)/libzedbsd-compiler-rt.a
	@mkdir -p $(dir $@)
	$(LD) -r --whole-archive $< --no-whole-archive -o $@

# The runtime objects are position-independent, so that the archive links into
# a static program, a PIE and a shared object.
VF2_RT_LIBC_STATIC_CFLAGS := $(filter-out -fno-pic -fno-pie,$(LIBC_STATIC_CFLAGS)) -fPIC -Isrc/libc/rt
# The integer members must not use a floating-point register.
VF2_RT_INT_LIBC_STATIC_CFLAGS := $(VF2_RT_LIBC_STATIC_CFLAGS)

RT_INT_OBJS := $(patsubst src/libc/rt/%.c,$(LIBC_OBJ_DIR)/rt/%.o,$(RT_INT_SOURCES))
RT_FP_OBJS := $(patsubst src/libc/rt/%.c,$(LIBC_OBJ_DIR)/rt/%.o,$(RT_FP_SOURCES))

$(RT_INT_OBJS): $(LIBC_OBJ_DIR)/rt/%.o: src/libc/rt/%.c src/libc/rt/rt.h
	@mkdir -p $(dir $@)
	$(CC) $(VF2_RT_INT_LIBC_STATIC_CFLAGS) -c $< -o $@

$(RT_FP_OBJS): $(LIBC_OBJ_DIR)/rt/%.o: src/libc/rt/%.c src/libc/rt/rt.h
	@mkdir -p $(dir $@)
	$(CC) $(VF2_RT_LIBC_STATIC_CFLAGS) -c $< -o $@

$(LIBC_OUT_DIR)/libzedbsd-builtins.a: $(RT_INT_OBJS) $(RT_FP_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(AR) rcsD $@ $^

# The same archive under the name the compiler driver looks for.
$(LIBC_OUT_DIR)/libclang_rt.builtins.a: $(LIBC_OUT_DIR)/libzedbsd-builtins.a
	@mkdir -p $(dir $@)
	cp -f $< $@

#
# CRT objects
#
$(LIBC_OUT_DIR)/crt0.o: $(CRT0_SRC)
	@mkdir -p $(dir $@)
	$(CC) --target=riscv64-unknown-zedbsd -march=rv64gc -mabi=lp64d -mno-relax -nostdinc -Iinclude -DHAL_ARCH_RISCV64 -DKERN_USER_ABI_RISCV64 -DKERN_USER_ABI_LP64 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -c $< -o $@

$(LIBC_OUT_DIR)/crt1.o: $(CRT1_SRC)
	@mkdir -p $(dir $@)
	$(CC) --target=riscv64-unknown-zedbsd -march=rv64gc -mabi=lp64d -mno-relax -nostdinc -Iinclude -DHAL_ARCH_RISCV64 -DKERN_USER_ABI_RISCV64 -DKERN_USER_ABI_LP64 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -c $< -o $@

#
# Dynamic linker (ld.so)
#
$(LIBC_OBJ_DIR)/dynamic/src/rtld/entry.o: src/rtld/entry-riscv64.S
	@mkdir -p $(dir $@)
	$(CC) --target=riscv64-unknown-zedbsd -march=rv64gc -mabi=lp64d -mno-relax -nostdinc -fPIC -c $< -o $@

$(LIBC_OBJ_DIR)/dynamic/src/rtld/rtld.o: src/rtld/rtld.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_DYNAMIC_CFLAGS) -DKERN_DYNAMIC_LIBC -c $< -o $@

$(LIBC_OBJ_DIR)/dynamic/src/rtld/string.o: src/rtld/string.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_DYNAMIC_CFLAGS) -DKERN_DYNAMIC_LIBC -c $< -o $@

$(LIBC_OUT_DIR)/ld.so: $(LIBC_OBJ_DIR)/dynamic/src/rtld/entry.o \
	$(LIBC_OBJ_DIR)/dynamic/src/rtld/rtld.o \
	$(LIBC_OBJ_DIR)/dynamic/src/rtld/string.o
	@mkdir -p $(dir $@)
	$(LD) -m elf64lriscv -shared -Bsymbolic -e _rtld_start --hash-style=sysv -z now -z relro -z separate-code -z max-page-size=4096 $^ -o $@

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
	$(LIBC_OUT_DIR)/libzedbsd-builtins.a \
	$(LIBC_OUT_DIR)/libclang_rt.builtins.a

.PHONY: libc-platform
libc-platform: $(LIBC_ALL_TARGETS)
