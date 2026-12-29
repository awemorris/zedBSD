# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Static (all, install) and shared (shared, install-shared) Linux builds of
# zedBSD's graphics libraries and test programs talking directly to /dev/gpuN.
#
# Invoke from the repository root:
#   make -f apps/gpu0-linux/Makefile [all|install|shared|install-shared] \
#        [GPU0_LINUX_CC=...] [GPU0_LINUX_AR=...] [GPU0_LINUX_BUILD=...] \
#        [GPU0_LINUX_INSTALL_MVIEW_DATA=n|y] [PREFIX=/usr] [DESTDIR=...]

.DEFAULT_GOAL := all

GPU0_LINUX_CC ?= gcc
GPU0_LINUX_AR ?= ar
GPU0_LINUX_BUILD ?= build/gpu0-linux
PREFIX ?= /usr
DESTDIR ?=

# -Wno-format-truncation: gcc warns where bounded display strings are truncated on purpose.
GPU0_LINUX_CFLAGS := -std=gnu17 -O2 -Wall -Wextra -Werror -Wno-format-truncation -D_GNU_SOURCE
GPU0_LINUX_CPPFLAGS := -DKEILAND_DATADIR='"$(PREFIX)/share"' \
	-I$(GPU0_LINUX_BUILD)/include -Iapps/keiland/include -I.

# musl defaults to a 128 KiB thread stack, while libvulkan creates threads
# with NULL attributes.  Set PT_GNU_STACK to 1 MiB to match zedBSD's default
# thread stack size; musl honors PT_GNU_STACK and glibc ignores it.
GPU0_LINUX_PROGRAM_LDFLAGS := -Wl,-z,stack-size=0x100000

# Copy only uapi and Vulkan headers into the build directory; never pass
# -Iinclude or -Iinclude/libc, which would shadow the Linux C library headers.
GPU0_LINUX_UAPI_HEADERS := $(sort $(wildcard include/uapi/*.h))
GPU0_LINUX_VULKAN_HEADERS := $(sort $(wildcard include/libc/vulkan/*.h include/libc/vulkan/vk_video/*.h))
GPU0_LINUX_HEADER_COPIES := \
	$(patsubst include/uapi/%,$(GPU0_LINUX_BUILD)/include/uapi/%,$(GPU0_LINUX_UAPI_HEADERS)) \
	$(patsubst include/libc/vulkan/%,$(GPU0_LINUX_BUILD)/include/vulkan/%,$(GPU0_LINUX_VULKAN_HEADERS))

GPU0_LINUX_LIBVULKAN_SOURCES := $(sort $(wildcard userland/desktop/libvulkan/*.c))
GPU0_LINUX_LIBWAYLAND_SOURCES := $(sort $(wildcard userland/desktop/libwayland/*.c))
GPU0_LINUX_MVIEW_SOURCES := $(sort $(wildcard userland/tests/mview/*.c)) userland/tests/vkdemo/display.c
GPU0_LINUX_VKQUAD_SOURCES := userland/tests/vkquad/main.c
GPU0_LINUX_VKCOMPUTE_SOURCES := userland/tests/vkcompute/main.c

GPU0_LINUX_LIBVULKAN_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj/%.o,$(GPU0_LINUX_LIBVULKAN_SOURCES))
GPU0_LINUX_LIBWAYLAND_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj/%.o,$(GPU0_LINUX_LIBWAYLAND_SOURCES))
GPU0_LINUX_MVIEW_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj/%.o,$(GPU0_LINUX_MVIEW_SOURCES))
GPU0_LINUX_VKQUAD_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj/%.o,$(GPU0_LINUX_VKQUAD_SOURCES))
GPU0_LINUX_VKCOMPUTE_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj/%.o,$(GPU0_LINUX_VKCOMPUTE_SOURCES))

GPU0_LINUX_ALL_OBJS := \
	$(GPU0_LINUX_LIBVULKAN_OBJS) \
	$(GPU0_LINUX_LIBWAYLAND_OBJS) \
	$(GPU0_LINUX_MVIEW_OBJS) \
	$(GPU0_LINUX_VKQUAD_OBJS) \
	$(GPU0_LINUX_VKCOMPUTE_OBJS)

GPU0_LINUX_MVIEW_AURORA_TEXTURES := $(sort $(wildcard userland/tests/mview/models/aurora/tex/*.pam))
GPU0_LINUX_MVIEW_TEXTURES := $(sort $(wildcard userland/tests/mview/models/qs40/tex/*.pam))
GPU0_LINUX_MVIEW_LITE_TEXTURES := $(sort $(wildcard userland/tests/mview/models/qs40-lite/tex/*.pam))
GPU0_LINUX_MVIEW_DATA_REL := \
	share/mview/aurora/model.txt \
	share/mview/aurora/rig.txt \
	$(patsubst userland/tests/mview/models/aurora/tex/%,share/mview/aurora/tex/%,$(GPU0_LINUX_MVIEW_AURORA_TEXTURES)) \
	share/mview/qs40/model.txt \
	share/mview/qs40/rig.txt \
	$(patsubst userland/tests/mview/models/qs40/tex/%,share/mview/qs40/tex/%,$(GPU0_LINUX_MVIEW_TEXTURES)) \
	share/mview/qs40-lite/model.txt \
	share/mview/qs40-lite/rig.txt \
	$(patsubst userland/tests/mview/models/qs40-lite/tex/%,share/mview/qs40-lite/tex/%,$(GPU0_LINUX_MVIEW_LITE_TEXTURES))

GPU0_LINUX_LIBVULKAN := $(GPU0_LINUX_BUILD)/lib/libvulkan.a
GPU0_LINUX_LIBWAYLAND := $(GPU0_LINUX_BUILD)/lib/libwayland-client.a
GPU0_LINUX_MVIEW := $(GPU0_LINUX_BUILD)/bin/mview
GPU0_LINUX_VKQUAD := $(GPU0_LINUX_BUILD)/bin/vkquad
GPU0_LINUX_VKCOMPUTE := $(GPU0_LINUX_BUILD)/bin/vkcompute
GPU0_LINUX_MVIEW_DATA := $(addprefix $(GPU0_LINUX_BUILD)/,$(GPU0_LINUX_MVIEW_DATA_REL))

GPU0_LINUX_ALL := \
	$(GPU0_LINUX_LIBVULKAN) \
	$(GPU0_LINUX_LIBWAYLAND) \
	$(GPU0_LINUX_MVIEW) \
	$(GPU0_LINUX_VKQUAD) \
	$(GPU0_LINUX_VKCOMPUTE) \
	$(GPU0_LINUX_MVIEW_DATA)

GPU0_LINUX_INSTALL := \
	lib/libvulkan.a \
	lib/libwayland-client.a \
	bin/mview \
	bin/vkquad \
	bin/vkcompute \
	$(GPU0_LINUX_MVIEW_DATA_REL)

.PHONY: all install

all: $(GPU0_LINUX_ALL)

$(GPU0_LINUX_BUILD)/include/uapi/%: include/uapi/%
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/include/vulkan/%: include/libc/vulkan/%
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/obj/%.o: %.c | $(GPU0_LINUX_HEADER_COPIES)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) $(GPU0_LINUX_CFLAGS) $(GPU0_LINUX_CPPFLAGS) -MMD -MP -c $< -o $@

$(GPU0_LINUX_LIBVULKAN): $(GPU0_LINUX_LIBVULKAN_OBJS)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_AR) rcs $@ $^

$(GPU0_LINUX_LIBWAYLAND): $(GPU0_LINUX_LIBWAYLAND_OBJS)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_AR) rcs $@ $^

$(GPU0_LINUX_MVIEW): $(GPU0_LINUX_MVIEW_OBJS) $(GPU0_LINUX_LIBVULKAN) $(GPU0_LINUX_LIBWAYLAND)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) -static $(GPU0_LINUX_PROGRAM_LDFLAGS) $(GPU0_LINUX_MVIEW_OBJS) $(GPU0_LINUX_LIBVULKAN) $(GPU0_LINUX_LIBWAYLAND) -lm -o $@

$(GPU0_LINUX_VKQUAD): $(GPU0_LINUX_VKQUAD_OBJS) $(GPU0_LINUX_LIBVULKAN) $(GPU0_LINUX_LIBWAYLAND)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) -static $(GPU0_LINUX_PROGRAM_LDFLAGS) $(GPU0_LINUX_VKQUAD_OBJS) $(GPU0_LINUX_LIBVULKAN) $(GPU0_LINUX_LIBWAYLAND) -lm -o $@

$(GPU0_LINUX_VKCOMPUTE): $(GPU0_LINUX_VKCOMPUTE_OBJS) $(GPU0_LINUX_LIBVULKAN) $(GPU0_LINUX_LIBWAYLAND)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) -static $(GPU0_LINUX_PROGRAM_LDFLAGS) $(GPU0_LINUX_VKCOMPUTE_OBJS) $(GPU0_LINUX_LIBVULKAN) $(GPU0_LINUX_LIBWAYLAND) -lm -o $@

$(GPU0_LINUX_BUILD)/share/mview/aurora/model.txt: userland/tests/mview/models/aurora/model.txt
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/share/mview/aurora/rig.txt: userland/tests/mview/models/aurora/rig.txt
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/share/mview/aurora/tex/%: userland/tests/mview/models/aurora/tex/%
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/share/mview/qs40/model.txt: userland/tests/mview/models/qs40/model.txt
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/share/mview/qs40/rig.txt: userland/tests/mview/models/qs40/rig.txt
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/share/mview/qs40/tex/%: userland/tests/mview/models/qs40/tex/%
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/share/mview/qs40-lite/model.txt: userland/tests/mview/models/qs40-lite/model.txt
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/share/mview/qs40-lite/rig.txt: userland/tests/mview/models/qs40-lite/rig.txt
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/share/mview/qs40-lite/tex/%: userland/tests/mview/models/qs40-lite/tex/%
	@mkdir -p $(dir $@)
	cp $< $@

install: all
	@set -e; for f in $(GPU0_LINUX_INSTALL); do \
		mode=0644; case $$f in bin/*) mode=0755 ;; esac; \
		install -D -m $$mode $(GPU0_LINUX_BUILD)/$$f $(DESTDIR)$(PREFIX)/$$f; \
	done

-include $(GPU0_LINUX_ALL_OBJS:.o=.d)

include $(dir $(lastword $(MAKEFILE_LIST)))shared.mk
