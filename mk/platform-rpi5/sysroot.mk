# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

PLATFORM_RPI5_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
REPO_ROOT         ?= $(abspath $(PLATFORM_RPI5_DIR)/../..)

# The sysroot is in the build directory, where the packages look for it.
SYSROOT     := $(abspath $(BUILD))/sysroot
SYSROOT_INC := $(SYSROOT)/usr/include
SYSROOT_LIB := $(SYSROOT)/usr/lib

PUBLIC_HEADERS := $(shell find include/libc include/uapi -type f ! -name '*~' 2>/dev/null | LC_ALL=C sort)

SYSROOT_COMPLETE_STAMP  := $(SYSROOT)/.zedbsd-sysroot-complete
HEADERS_INSTALLED_STAMP := $(SYSROOT)/.headers-installed

.PHONY: sysroot-platform
sysroot-platform: $(SYSROOT_COMPLETE_STAMP)

# Install public headers into sysroot (only those whose contents changed, so the others keep their time)
$(HEADERS_INSTALLED_STAMP): $(PUBLIC_HEADERS)
	@mkdir -p $(SYSROOT_INC)
	@for header in $(PUBLIC_HEADERS); do \
		case "$$header" in \
		include/libc/*) relative="$${header#include/libc/}" ;; \
		include/uapi/*) relative="$${header#include/}" ;; \
		*) continue ;; \
		esac; \
		mkdir -p "$$(dirname "$(SYSROOT_INC)/$$relative")"; \
		cmp -s "$$header" "$(SYSROOT_INC)/$$relative" || cp -f "$$header" "$(SYSROOT_INC)/$$relative"; \
	done
	@touch $@

# The layout of the program that checks the sysroot.
SYSROOT_SMOKE_LDFLAGS := -Wl,-T,$(SYSROOT_LIB)/zedbsd/arm64/user.ld

# Complete sysroot by copying libraries from libc build and verifying with smoke link
$(SYSROOT_COMPLETE_STAMP): $(HEADERS_INSTALLED_STAMP) $(LIBC_ALL_TARGETS)
	@mkdir -p $(SYSROOT_LIB)/zedbsd/arm64 $(SYSROOT_LIB)/zedbsd/rpi5 $(SYSROOT_LIB)/zedbsd/aarch64 $(BUILD)/dynamic
	cp -f $(LIBC_OUT_DIR)/libc.a $(LIBC_OUT_DIR)/libc.so $(SYSROOT_LIB)/
	cp -f $(LIBC_EMPTY_ARCHIVES) $(SYSROOT_LIB)/
	@# No libm.so is kept beside the libraries, so that -lm finds the
	@# empty libm.a and a program needs only libc.so.
	rm -f $(SYSROOT_LIB)/libm.so $(BUILD)/dynamic/libm.so
	cp -f $(LIBC_OUT_DIR)/libutil.a $(LIBC_OUT_DIR)/libutil.so $(SYSROOT_LIB)/
	cp -f $(LIBC_OUT_DIR)/libc.o $(SYSROOT_LIB)/
	cp -f $(LIBC_OUT_DIR)/crt0.o $(LIBC_OUT_DIR)/crt1.o $(SYSROOT_LIB)/
	cp -f $(LIBC_OUT_DIR)/libzedbsd-compiler-rt.a $(LIBC_OUT_DIR)/libzedbsd-compiler-rt.o $(SYSROOT_LIB)/
	cp -f $(LIBC_OUT_DIR)/libzedbsd-builtins.a $(LIBC_OUT_DIR)/libclang_rt.builtins.a $(SYSROOT_LIB)/
	cp -f $(LIBC_OUT_DIR)/ld.so $(SYSROOT_LIB)/
	cp -f $(LIBC_OUT_DIR)/libc.so $(LIBC_OUT_DIR)/libutil.so $(LIBC_OUT_DIR)/ld.so $(BUILD)/dynamic/
	cp -f mk/platform-rpi5/user.ld mk/platform-rpi5/vmunix.ld $(SYSROOT_LIB)/zedbsd/arm64/
	cp -f mk/platform-rpi5/user.ld mk/platform-rpi5/vmunix.ld $(SYSROOT_LIB)/zedbsd/rpi5/
	cp -f mk/platform-rpi5/user.ld mk/platform-rpi5/vmunix.ld $(SYSROOT_LIB)/zedbsd/aarch64/
	@printf '%s\n' '#include <stdint.h>' 'volatile __int128 smoke_i = 3; volatile unsigned __int128 smoke_u = 3; volatile long double smoke_x = 3.0L;' 'int main(void) { long double a = (long double)smoke_i + (long double)smoke_u; __int128 b = (__int128)smoke_x; unsigned __int128 c = (unsigned __int128)smoke_x; return (int)sizeof(uintptr_t) + (int)(a - 6.0L) + (int)(b - 3) + (int)(c - 3); }' > $(SYSROOT)/smoke.c
	$(CC) --target=aarch64-unknown-zedbsd --sysroot=$(SYSROOT) -march=armv8-a -mno-outline-atomics -DHAL_ARCH_ARM64 -DKERN_USER_ABI_AARCH64 -DKERN_USER_ABI_LP64 -nostdinc -isystem $(SYSROOT_INC) -ffreestanding -fno-pic -fno-pie -fno-stack-protector -c $(SYSROOT)/smoke.c -o $(SYSROOT)/smoke.o
	$(CC) --target=aarch64-unknown-zedbsd --sysroot=$(SYSROOT) -nostdlib -static -Wl,--build-id=none $(SYSROOT_SMOKE_LDFLAGS) $(SYSROOT_LIB)/crt0.o $(SYSROOT)/smoke.o -Wl,--start-group $(SYSROOT_LIB)/libc.a $(SYSROOT_LIB)/libzedbsd-compiler-rt.a $(SYSROOT_LIB)/libzedbsd-builtins.a -Wl,--end-group -o $(SYSROOT)/smoke.elf
	@$(READELF) -h $(SYSROOT)/smoke.elf | grep -F 'AArch64' >/dev/null
	@if $(NM) -u $(SYSROOT)/smoke.elf | grep .; then \
		echo "sysroot: smoke link retained undefined symbols" >&2; exit 1; \
	fi
	@touch $@
