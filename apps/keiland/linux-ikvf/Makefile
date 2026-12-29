# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# The Linux IKVF build of the Keiland desktop.  It builds zedBSD's libvulkan
# and GPU/display backend unchanged on top of /dev/gpu0 while reusing Linux
# input, audio, network and desktop packaging from apps/keiland/linux.
#
#   make -f apps/keiland/linux-ikvf/Makefile
#   make -C apps/keiland/linux-ikvf
#   make -f apps/keiland/linux-ikvf/Makefile install DESTDIR=...

KEILAND_REPO_ROOT := $(abspath $(dir $(abspath $(lastword $(MAKEFILE_LIST))))../../..)

# Started outside the repository root: run the same goals again from the root.
ifneq ($(CURDIR),$(KEILAND_REPO_ROOT))

# A make already sent here that still is not in the root would loop.
ifneq ($(KEILAND_FORWARDED),)
$(error apps/keiland/linux-ikvf/Makefile: the repository root $(KEILAND_REPO_ROOT) is not the current directory $(CURDIR))
endif

KEILAND_FORWARD_GOALS := $(or $(MAKECMDGOALS),all)
.PHONY: keiland-forward $(KEILAND_FORWARD_GOALS)
keiland-forward:
	@$(MAKE) -C $(KEILAND_REPO_ROOT) -f apps/keiland/linux-ikvf/Makefile KEILAND_FORWARDED=1 $(MAKECMDGOALS)
$(KEILAND_FORWARD_GOALS): keiland-forward
	@:

else

# Started in the repository root: build all packages by default.
.DEFAULT_GOAL := all

KEILAND_LINUX_BUILD ?= build/keiland-linux-ikvf
KEILAND_PREFIX ?= /opt/keiland-ikvf
DESTDIR ?=
KEILAND_LINUX_OPT ?= -O2 -g
KEILAND_LINUX_EXTRA_CPPFLAGS ?=

KEILAND_IKVF_EXTRA_CPPFLAGS := \
	-Iapps/keiland/linux-ikvf/compat/include \
	-include apps/keiland/linux-ikvf/compat/include/keiland-ikvf-compat.h \
	$(KEILAND_LINUX_EXTRA_CPPFLAGS)

# Copy uapi and Vulkan headers (preserving subdirectories such as vk_video/)
# before invoking apps/keiland/linux/Makefile so rules.mk never misses them
# under parallel builds and never falls back to host /usr/include headers.
KEILAND_IKVF_UAPI_HEADERS := $(sort $(wildcard include/uapi/*.h))
KEILAND_IKVF_VULKAN_HEADERS := $(sort $(shell find include/libc/vulkan -type f -name '*.h'))
KEILAND_IKVF_HEADER_COPIES := \
	$(patsubst include/uapi/%,$(KEILAND_LINUX_BUILD)/include/uapi/%,$(KEILAND_IKVF_UAPI_HEADERS)) \
	$(patsubst include/libc/vulkan/%,$(KEILAND_LINUX_BUILD)/include/vulkan/%,$(KEILAND_IKVF_VULKAN_HEADERS))

$(KEILAND_LINUX_BUILD)/include/uapi/%: include/uapi/%
	@mkdir -p $(dir $@)
	cp $< $@

$(KEILAND_LINUX_BUILD)/include/vulkan/%: include/libc/vulkan/%
	@mkdir -p $(dir $@)
	cp $< $@

# Build the hidden compatibility object with the same PIC and warning flags
# before linking any shared library or program.
KEILAND_IKVF_COMPAT_SRC := apps/keiland/linux-ikvf/compat/compat.c
KEILAND_IKVF_COMPAT_OBJ := $(KEILAND_LINUX_BUILD)/obj/apps/keiland/linux-ikvf/compat/compat.o
KEILAND_IKVF_COMPAT_CFLAGS := $(KEILAND_LINUX_OPT) -std=gnu17 -Wall -Wextra -Werror -fPIC
KEILAND_IKVF_COMPAT_CPPFLAGS := -D_GNU_SOURCE $(KEILAND_IKVF_EXTRA_CPPFLAGS)

-include $(KEILAND_IKVF_COMPAT_OBJ:.o=.d)

$(KEILAND_IKVF_COMPAT_OBJ): $(KEILAND_IKVF_COMPAT_SRC) | $(KEILAND_IKVF_HEADER_COPIES)
	@mkdir -p $(dir $@)
	$(CC) $(KEILAND_IKVF_COMPAT_CFLAGS) $(KEILAND_IKVF_COMPAT_CPPFLAGS) -MMD -MP -c $< -o $@

KEILAND_IKVF_PACKAGES := \
	userland/base/libz/Makefile.linux \
	userland/desktop/libpng/Makefile.linux \
	userland/desktop/libjpeg/Makefile.linux \
	userland/desktop/libgif/Makefile.linux \
	apps/keiland/linux/compat/Makefile.linux \
	userland/desktop/libwayland/Makefile.linux \
	userland/desktop/libtruetype/Makefile.linux \
	apps/keiland/linux-ikvf/libvulkan.mk \
	apps/keiland/linux-ikvf/backend.mk \
	userland/desktop/libkeiland/Makefile.linux \
	userland/desktop/wayland/Makefile.linux \
	userland/tests/wlshm/Makefile.linux

KEILAND_IKVF_MAKE_ARGS := \
	KEILAND_LINUX_BUILD='$(KEILAND_LINUX_BUILD)' \
	KEILAND_PREFIX='$(KEILAND_PREFIX)' \
	KEILAND_LINUX_OPT='$(KEILAND_LINUX_OPT)' \
	CC='$(CC)' \
	KEILAND_LINUX_EXTRA_CPPFLAGS='$(KEILAND_IKVF_EXTRA_CPPFLAGS)' \
	KEILAND_LINUX_PACKAGES='$(KEILAND_IKVF_PACKAGES)'

# Forward AR only when the caller overrode Make's built-in default.
ifneq ($(origin AR),default)
KEILAND_IKVF_MAKE_ARGS += AR='$(AR)'
endif

# Forward DESTDIR when installing into a staging directory.
ifneq ($(DESTDIR),)
KEILAND_IKVF_MAKE_ARGS += DESTDIR='$(DESTDIR)'
endif

.PHONY: prepare all install header-dependencies print-sources

prepare: $(KEILAND_IKVF_HEADER_COPIES) $(KEILAND_IKVF_COMPAT_OBJ)

all: prepare
	$(MAKE) -f apps/keiland/linux/Makefile $(KEILAND_IKVF_MAKE_ARGS) all

install: prepare
	$(MAKE) -f apps/keiland/linux/Makefile $(KEILAND_IKVF_MAKE_ARGS) install

header-dependencies: prepare
	$(MAKE) -f apps/keiland/linux/Makefile $(KEILAND_IKVF_MAKE_ARGS) header-dependencies

print-sources:
	$(MAKE) -f apps/keiland/linux/Makefile $(KEILAND_IKVF_MAKE_ARGS) print-sources

endif
