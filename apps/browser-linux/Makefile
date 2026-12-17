# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# The build of the programs that run libkeiland on a plain Wayland compositor of
# Linux, to try them there.  The host's compiler builds into
# $(BROWSER_LINUX_BUILD); there is no install and no package.
#
#   make -f apps/browser-linux/Makefile [-jN] [all]    (from the repository root)
#   make -C apps/browser-linux ...                     (the same from here)
#   ... keiland                                        (libkeiland.so, bin/kuidemo and the fonts)
#   ... browser                                        (libbrowser.so, bin/browser and share/browser/*.html)
#   ... keiland-objects flags print-keiland-excluded   (what the stubs' generator reads)
#   ... print-browser-excluded                         (the engine's files this build leaves out)
#   ... clean                                          (removes $(BROWSER_LINUX_BUILD))
#
# Every path below is written from the repository root, so a make started in
# another directory runs again there with the same goals.

BROWSER_LINUX_REPO_ROOT := $(abspath $(dir $(abspath $(lastword $(MAKEFILE_LIST))))../..)

# Started outside the repository root: run the same goals again from the root.
ifneq ($(CURDIR),$(BROWSER_LINUX_REPO_ROOT))

# A make already sent here that still is not in the root would loop.
ifneq ($(BROWSER_LINUX_FORWARDED),)
$(error apps/browser-linux/Makefile: the repository root $(BROWSER_LINUX_REPO_ROOT) is not the current directory $(CURDIR))
endif

BROWSER_LINUX_FORWARD_GOALS := $(or $(MAKECMDGOALS),all)
.PHONY: browser-linux-forward $(BROWSER_LINUX_FORWARD_GOALS)
browser-linux-forward:
	@$(MAKE) -C $(BROWSER_LINUX_REPO_ROOT) -f apps/browser-linux/Makefile BROWSER_LINUX_FORWARDED=1 $(MAKECMDGOALS)
$(BROWSER_LINUX_FORWARD_GOALS): browser-linux-forward
	@:

else

# Started in the repository root: the goals are run here.
.DEFAULT_GOAL := all

BROWSER_LINUX_BUILD ?= build/browser-linux
BROWSER_LINUX_OPT ?= -O2 -g
# A sanitizer for the whole build, for example address,undefined.
BROWSER_LINUX_SANITIZE ?=

# The build rules and macros are in rules.mk; they read these.
KEILAND_LINUX_BUILD := $(BROWSER_LINUX_BUILD)
KEILAND_PREFIX := $(abspath $(BROWSER_LINUX_BUILD))
KEILAND_LINUX_OPT := $(BROWSER_LINUX_OPT) $(if $(BROWSER_LINUX_SANITIZE),-fsanitize=$(BROWSER_LINUX_SANITIZE) -fno-omit-frame-pointer)
# The Debian multiarch name of the host (clang has no -print-multiarch on Debian 19).
KEILAND_LINUX_MULTIARCH ?= $(shell gcc -print-multiarch 2>/dev/null || dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null)
KEILAND_LINUX_EXTRA_CPPFLAGS ?=

include apps/keiland-linux/rules.mk
ifneq ($(strip $(BROWSER_LINUX_SANITIZE)),)
KEILAND_LINUX_LDFLAGS += -fsanitize=$(BROWSER_LINUX_SANITIZE)
endif

# gcc is the default compiler; clang is told from it by the first line of its version.
BROWSER_LINUX_CC_IS_CLANG := $(findstring clang,$(shell $(CC) --version 2>/dev/null | head -n 1))

# clang does not link a sanitizer's runtime into a shared library, so -z defs stops at the __asan_* symbols.
ifneq ($(strip $(BROWSER_LINUX_SANITIZE)),)
ifneq ($(BROWSER_LINUX_CC_IS_CLANG),)
KEILAND_LINUX_LDFLAGS += -shared-libsan
endif
endif

include userland/base/libz-compat/Makefile.linux
include userland/desktop/libpng-compat/Makefile.linux
include userland/desktop/libjpeg-compat/Makefile.linux
include userland/desktop/libgif-compat/Makefile.linux
include userland/desktop/libwayland/Makefile.linux
include userland/desktop/libtruetype/Makefile.linux
include userland/desktop/libvulkan-compat/Makefile.linux
include apps/libkeiland/linux/Makefile.linux
include userland/tests/kuidemo/Makefile.linux

# The fonts libkeiland reads from $(KEILAND_PREFIX)/share/fonts.
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland.ttf,userland/desktop/fonts/mahora/Mahora-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-bold.ttf,userland/desktop/fonts/mahora/Mahora-Bold.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-mono.ttf,userland/desktop/fonts/mahora/Mahora-Mono.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-fallback-mono.ttf,userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-fallback.ttf,userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf))

# The list of libkeiland's own files, to see which the layer leaves out.
include userland/desktop/libkeiland/sources.mk

# The lists of the browser's engine and of the program.
include userland/desktop/libbrowser/sources.mk
include userland/desktop/libmedia/sources.mk
include userland/desktop/libwebp-compat/sources.mk
include userland/base/libcrypto-compat/sources.mk
include userland/base/libssl-compat/sources.mk
include userland/desktop/browser/sources.mk

# The engine files of zedBSD that the host cannot build.
BROWSER_LINUX_ENGINE_EXCLUDED :=
# The media, WebP, TLS and crypto code is built into the engine's library; its version script
# lets only the engine's own calls out.
BROWSER_LINUX_ENGINE_SOURCES := $(filter-out $(BROWSER_LINUX_ENGINE_EXCLUDED), \
	$(LIBBROWSER_SOURCES) $(LIBMEDIA_SOURCES) $(LIBWEBP_COMPAT_SOURCES) \
	$(LIBCRYPTO_COMPAT_SOURCES) $(LIBCRYPTO_COMPAT_POSIX_SOURCES) $(LIBSSL_COMPAT_SOURCES))
$(eval $(call KEILAND_LINUX_LIBRARY,browser,libbrowser.so,$(BROWSER_LINUX_ENGINE_SOURCES), \
	libtruetype.so libjpeg-compat.so libpng-compat.so libz-compat.so libgif-compat.so libvulkan.so.1, \
	-lm -ldl -lpthread,userland/desktop/libbrowser/exports.map))

# The engine reads the kernel's uapi headers and zedBSD's Vulkan extension header, which reads
# the Vulkan headers of the host beside it.
BROWSER_LINUX_UAPI_HEADERS := $(shell find include/uapi -type f -name '*.h')
BROWSER_LINUX_HEADER_COPIES := $(patsubst include/%,$(BROWSER_LINUX_BUILD)/include/%,$(BROWSER_LINUX_UAPI_HEADERS)) \
	$(BROWSER_LINUX_BUILD)/include/vulkan/vulkan_zedbsd.h \
	$(BROWSER_LINUX_BUILD)/include/vulkan/vulkan_core.h \
	$(BROWSER_LINUX_BUILD)/include/vulkan/vk_platform.h

$(BROWSER_LINUX_BUILD)/include/uapi/%: include/uapi/%
	@mkdir -p $(dir $@)
	cp $< $@

$(BROWSER_LINUX_BUILD)/include/vulkan/vulkan_zedbsd.h: include/libc/vulkan/vulkan_zedbsd.h
	@mkdir -p $(dir $@)
	cp $< $@

$(BROWSER_LINUX_BUILD)/include/vulkan/%.h: /usr/include/vulkan/%.h
	@mkdir -p $(dir $@)
	cp $< $@

BROWSER_LINUX_ENGINE_OBJECTS := $(patsubst %.c,$(BROWSER_LINUX_BUILD)/obj/%.o,$(BROWSER_LINUX_ENGINE_SOURCES))
# gcc cannot see through some of the engine's initialisation; clang rejects the option.
BROWSER_LINUX_ENGINE_WARNINGS := $(if $(BROWSER_LINUX_CC_IS_CLANG),,-Wno-maybe-uninitialized)
$(BROWSER_LINUX_ENGINE_OBJECTS): KEILAND_LINUX_CPPFLAGS += -Iuserland/desktop/libbrowser -Iuserland/desktop/browser -Iuserland/desktop/libmedia
$(BROWSER_LINUX_ENGINE_OBJECTS): KEILAND_LINUX_CFLAGS += $(BROWSER_LINUX_ENGINE_WARNINGS)
$(BROWSER_LINUX_ENGINE_OBJECTS): | $(BROWSER_LINUX_HEADER_COPIES)

# The program.
BROWSER_LINUX_PROGRAM_SOURCES := $(KEILAND_BROWSER_SOURCES)
$(eval $(call KEILAND_LINUX_PROGRAM,browser,bin,$(BROWSER_LINUX_PROGRAM_SOURCES), \
	libbrowser.so libkeiland.so libvulkan.so.1 libwayland-client.so libz-compat.so,-lm -lpthread))
KEILAND_LINUX_CPPFLAGS_userland_desktop_browser_ := -Iuserland/desktop/browser
KEILAND_LINUX_CPPFLAGS_userland_desktop_browser_shell_ := -Iuserland/desktop/browser
$(patsubst %.c,$(BROWSER_LINUX_BUILD)/obj/%.o,$(BROWSER_LINUX_PROGRAM_SOURCES)): | $(BROWSER_LINUX_HEADER_COPIES)

$(eval $(call KEILAND_LINUX_DATA,share/browser/start.html,$(KEILAND_BROWSER_DIR)/data/start.html))
$(eval $(call KEILAND_LINUX_DATA,share/browser/about.html,$(KEILAND_BROWSER_DIR)/data/about.html))
$(eval $(call KEILAND_LINUX_DATA,share/browser/text.html,$(KEILAND_BROWSER_DIR)/data/text.html))

BROWSER_LINUX_FONTS := $(addprefix $(BROWSER_LINUX_BUILD)/share/fonts/,keiland.ttf keiland-bold.ttf keiland-mono.ttf \
	keiland-fallback-mono.ttf keiland-fallback.ttf)

.PHONY: all keiland browser keiland-objects flags print-keiland-excluded print-browser-excluded clean

all: keiland browser

keiland: $(BROWSER_LINUX_BUILD)/lib/libkeiland.so $(BROWSER_LINUX_BUILD)/bin/kuidemo $(BROWSER_LINUX_FONTS)

browser: $(BROWSER_LINUX_BUILD)/lib/libbrowser.so $(BROWSER_LINUX_BUILD)/bin/browser \
	$(addprefix $(BROWSER_LINUX_BUILD)/share/browser/,start.html about.html text.html) $(BROWSER_LINUX_FONTS)

# The objects of the layer's files but the stubs, which the generator makes the stubs from.
keiland-objects: $(LIBKEILAND_LINUX_OBJECTS)

# The flags a program or a test outside this file builds with, one NAME=value a line.
flags:
	@echo 'CC=$(CC)'
	@echo 'KEILAND_LINUX_CFLAGS=$(KEILAND_LINUX_CFLAGS)'
	@echo 'KEILAND_LINUX_CPPFLAGS=$(KEILAND_LINUX_CPPFLAGS)'
	@echo 'KEILAND_LINUX_LDFLAGS=$(KEILAND_LINUX_LDFLAGS)'
	@echo 'LIBKEILAND_LINUX_OBJECTS=$(LIBKEILAND_LINUX_OBJECTS)'

# The files of libkeiland that neither list of the layer has.
print-keiland-excluded:
	@printf '%s\n' $(sort $(filter-out $(LIBKEILAND_LINUX_COMMON_SOURCES) $(LIBKEILAND_LINUX_WAYLAND_SOURCES),$(LIBKEILAND_SOURCES)))

# The engine files of zedBSD that this build leaves out, one a line.
print-browser-excluded:
	@$(if $(strip $(BROWSER_LINUX_ENGINE_EXCLUDED)),printf '%s\n' $(BROWSER_LINUX_ENGINE_EXCLUDED))

# Removes this build's output only; refuses an output directory that is empty, the root or build itself.
clean:
	@case "$(BROWSER_LINUX_BUILD)" in ""|/|.|build|build/|./build) echo "refusing to clean '$(BROWSER_LINUX_BUILD)'"; exit 1;; esac
	rm -rf -- "$(BROWSER_LINUX_BUILD)"

endif
