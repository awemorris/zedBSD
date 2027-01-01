# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# The build of the programs that run libkeiland on a plain Wayland compositor of
# Linux, to try them there.  The host's compiler builds into
# $(MIKUSCAPE_LINUX_BUILD); there is no install and no package.
#
#   make -f apps/browser/linux/Makefile [-jN] [all]    (from the repository root)
#   make -C apps/browser/linux ...                     (the same from here)
#   ... keiland                                        (libkeiland.so, bin/kuidemo and the fonts)
#   ... browser                                        (libbrowser.so, bin/browser and share/browser/*.html)
#   ... gles-host                                      (libzed-egl.so and libzed-gles.so, not part of all)
#   ... keiland-objects flags print-keiland-excluded   (what the stubs' generator reads)
#   ... print-browser-excluded                         (the engine's files this build leaves out)
#   ... clean                                          (removes $(MIKUSCAPE_LINUX_BUILD))
#
# Every path below is written from the repository root, so a make started in
# another directory runs again there with the same goals.

MIKUSCAPE_LINUX_REPO_ROOT := $(abspath $(dir $(abspath $(lastword $(MAKEFILE_LIST))))../../..)

# Started outside the repository root: run the same goals again from the root.
ifneq ($(CURDIR),$(MIKUSCAPE_LINUX_REPO_ROOT))

# A make already sent here that still is not in the root would loop.
ifneq ($(MIKUSCAPE_LINUX_FORWARDED),)
$(error apps/browser/linux/Makefile: the repository root $(MIKUSCAPE_LINUX_REPO_ROOT) is not the current directory $(CURDIR))
endif

MIKUSCAPE_LINUX_FORWARD_GOALS := $(or $(MAKECMDGOALS),all)
.PHONY: browser-linux-forward $(MIKUSCAPE_LINUX_FORWARD_GOALS)
browser-linux-forward:
	@$(MAKE) -C $(MIKUSCAPE_LINUX_REPO_ROOT) -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_FORWARDED=1 $(MAKECMDGOALS)
$(MIKUSCAPE_LINUX_FORWARD_GOALS): browser-linux-forward
	@:

else

# Started in the repository root: the goals are run here.
.DEFAULT_GOAL := all

MIKUSCAPE_LINUX_BUILD ?= build/browser-linux
MIKUSCAPE_LINUX_OPT ?= -O2 -g
# A sanitizer for the whole build, for example address,undefined.
MIKUSCAPE_LINUX_SANITIZE ?=

# The build rules and macros are in rules.mk; they read these.
KEILAND_LINUX_BUILD := $(MIKUSCAPE_LINUX_BUILD)
KEILAND_PREFIX := $(abspath $(MIKUSCAPE_LINUX_BUILD))
KEILAND_LINUX_OPT := $(MIKUSCAPE_LINUX_OPT) $(if $(MIKUSCAPE_LINUX_SANITIZE),-fsanitize=$(MIKUSCAPE_LINUX_SANITIZE) -fno-omit-frame-pointer)
# The Debian multiarch name of the host (clang has no -print-multiarch on Debian 19).
KEILAND_LINUX_MULTIARCH ?= $(shell gcc -print-multiarch 2>/dev/null || dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null)
KEILAND_LINUX_EXTRA_CPPFLAGS ?=

include apps/keiland/linux/rules.mk
ifneq ($(strip $(MIKUSCAPE_LINUX_SANITIZE)),)
KEILAND_LINUX_LDFLAGS += -fsanitize=$(MIKUSCAPE_LINUX_SANITIZE)
endif

# gcc is the default compiler; clang is told from it by the first line of its version.
MIKUSCAPE_LINUX_CC_IS_CLANG := $(findstring clang,$(shell $(CC) --version 2>/dev/null | head -n 1))

# clang does not link a sanitizer's runtime into a shared library, so -z defs stops at the __asan_* symbols.
ifneq ($(strip $(MIKUSCAPE_LINUX_SANITIZE)),)
ifneq ($(MIKUSCAPE_LINUX_CC_IS_CLANG),)
KEILAND_LINUX_LDFLAGS += -shared-libsan
endif
endif

include userland/base/libz/Makefile.linux
include userland/desktop/libpng/Makefile.linux
include userland/desktop/libjpeg/Makefile.linux
include userland/desktop/libgif/Makefile.linux
include userland/desktop/libwayland/Makefile.linux
include userland/desktop/libtruetype/Makefile.linux
# The PDF reader and the helper that reads a document in a process of its own.
include apps/keiland/linux/compat/Makefile.linux
include userland/desktop/libpdf/Makefile.linux
include userland/desktop/pdfhelper/Makefile.linux
include apps/libvulkan/Makefile.linux
# zedBSD's EGL and OpenGL ES over that Vulkan; built by the gles-host goal only.
include userland/desktop/libegl/Makefile.linux
include userland/desktop/libglesv2/Makefile.linux
include apps/libkeiland/linux/Makefile.linux
include userland/tests/kuidemo/Makefile.linux

# The fonts libkeiland reads from $(KEILAND_PREFIX)/share/fonts.
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland.ttf,userland/desktop/fonts/mahora/Mahora-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-bold.ttf,userland/desktop/fonts/mahora/Mahora-Bold.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-mono.ttf,userland/desktop/fonts/mahora/Mahora-Mono.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-fallback-mono.ttf,userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-fallback.ttf,userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-fallback-ja.ttf,userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-emoji.ttf,userland/desktop/fonts/noto-color-emoji/NotoColorEmoji-2.051.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-arabic.ttf,userland/desktop/fonts/noto-sans-arabic/NotoSansArabic-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-hebrew.ttf,userland/desktop/fonts/noto-sans-hebrew/NotoSansHebrew-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-thai.ttf,userland/desktop/fonts/noto-sans-thai/NotoSansThai-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-hangul.ttf,userland/desktop/fonts/gothic-a1/GothicA1-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-symbols2.ttf,userland/desktop/fonts/noto-sans-symbols2/NotoSansSymbols2-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-symbols.ttf,userland/desktop/fonts/noto-sans-symbols/NotoSansSymbols-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-math.ttf,userland/desktop/fonts/noto-sans-math/NotoSansMath-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-latin.ttf,userland/desktop/fonts/noto-sans/NotoSans-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-yi.ttf,userland/desktop/fonts/noto-sans-yi/NotoSansYi-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-devanagari.ttf,userland/desktop/fonts/noto-sans-devanagari/NotoSansDevanagari-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-bengali.ttf,userland/desktop/fonts/noto-sans-bengali/NotoSansBengali-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-kannada.ttf,userland/desktop/fonts/noto-sans-kannada/NotoSansKannada-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-canadian.ttf,userland/desktop/fonts/noto-sans-canadian-aboriginal/NotoSansCanadianAboriginal-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-tibetan.ttf,userland/desktop/fonts/noto-serif-tibetan/NotoSerifTibetan-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-armenian.ttf,userland/desktop/fonts/noto-sans-armenian/NotoSansArmenian-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-georgian.ttf,userland/desktop/fonts/noto-sans-georgian/NotoSansGeorgian-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-ethiopic.ttf,userland/desktop/fonts/noto-sans-ethiopic/NotoSansEthiopic-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-lao.ttf,userland/desktop/fonts/noto-sans-lao/NotoSansLao-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-thaana.ttf,userland/desktop/fonts/noto-sans-thaana/NotoSansThaana-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-cham.ttf,userland/desktop/fonts/noto-sans-cham/NotoSansCham-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-batak.ttf,userland/desktop/fonts/noto-sans-batak/NotoSansBatak-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-tai-viet.ttf,userland/desktop/fonts/noto-sans-tai-viet/NotoSansTaiViet-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-tai-le.ttf,userland/desktop/fonts/noto-sans-tai-le/NotoSansTaiLe-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-vai.ttf,userland/desktop/fonts/noto-sans-vai/NotoSansVai-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-linear-a.ttf,userland/desktop/fonts/noto-sans-linear-a/NotoSansLinearA-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-tagbanwa.ttf,userland/desktop/fonts/noto-sans-tagbanwa/NotoSansTagbanwa-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-lepcha.ttf,userland/desktop/fonts/noto-sans-lepcha/NotoSansLepcha-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-pahlavi.ttf,userland/desktop/fonts/noto-sans-inscriptional-pahlavi/NotoSansInscriptionalPahlavi-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-balinese.ttf,userland/desktop/fonts/noto-sans-balinese/NotoSansBalinese-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-egyptian.ttf,userland/desktop/fonts/noto-sans-egyptian-hieroglyphs/NotoSansEgyptianHieroglyphs-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-tamil.ttf,userland/desktop/fonts/noto-sans-tamil/NotoSansTamil-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-telugu.ttf,userland/desktop/fonts/noto-sans-telugu/NotoSansTelugu-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-gujarati.ttf,userland/desktop/fonts/noto-sans-gujarati/NotoSansGujarati-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-gurmukhi.ttf,userland/desktop/fonts/noto-sans-gurmukhi/NotoSansGurmukhi-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-malayalam.ttf,userland/desktop/fonts/noto-sans-malayalam/NotoSansMalayalam-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-sinhala.ttf,userland/desktop/fonts/noto-sans-sinhala/NotoSansSinhala-Regular.ttf))
$(eval $(call KEILAND_LINUX_DATA,share/fonts/keiland-oriya.ttf,userland/desktop/fonts/noto-sans-oriya/NotoSansOriya-Regular.ttf))

# The licenses of those fonts, which go with them.
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/Mahora-LICENSE.txt,userland/desktop/fonts/mahora/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/JetBrainsMono-OFL.txt,userland/desktop/fonts/jetbrains-mono/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/DroidSansFallback-LICENSE.txt,userland/desktop/fonts/droid-sans-fallback/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/VL-Gothic-LICENSE.txt,userland/desktop/fonts/vl-gothic/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansArabic-OFL.txt,userland/desktop/fonts/noto-sans-arabic/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansHebrew-OFL.txt,userland/desktop/fonts/noto-sans-hebrew/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansThai-OFL.txt,userland/desktop/fonts/noto-sans-thai/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/GothicA1-OFL.txt,userland/desktop/fonts/gothic-a1/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansSymbols2-OFL.txt,userland/desktop/fonts/noto-sans-symbols2/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansSymbols-OFL.txt,userland/desktop/fonts/noto-sans-symbols/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansMath-OFL.txt,userland/desktop/fonts/noto-sans-math/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSans-OFL.txt,userland/desktop/fonts/noto-sans/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansYi-OFL.txt,userland/desktop/fonts/noto-sans-yi/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansDevanagari-OFL.txt,userland/desktop/fonts/noto-sans-devanagari/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansBengali-OFL.txt,userland/desktop/fonts/noto-sans-bengali/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansKannada-OFL.txt,userland/desktop/fonts/noto-sans-kannada/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansCanadianAboriginal-OFL.txt,userland/desktop/fonts/noto-sans-canadian-aboriginal/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSerifTibetan-OFL.txt,userland/desktop/fonts/noto-serif-tibetan/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansArmenian-OFL.txt,userland/desktop/fonts/noto-sans-armenian/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansGeorgian-OFL.txt,userland/desktop/fonts/noto-sans-georgian/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansEthiopic-OFL.txt,userland/desktop/fonts/noto-sans-ethiopic/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansLao-OFL.txt,userland/desktop/fonts/noto-sans-lao/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansThaana-OFL.txt,userland/desktop/fonts/noto-sans-thaana/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansCham-OFL.txt,userland/desktop/fonts/noto-sans-cham/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansBatak-OFL.txt,userland/desktop/fonts/noto-sans-batak/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansTaiViet-OFL.txt,userland/desktop/fonts/noto-sans-tai-viet/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansTaiLe-OFL.txt,userland/desktop/fonts/noto-sans-tai-le/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansVai-OFL.txt,userland/desktop/fonts/noto-sans-vai/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansLinearA-OFL.txt,userland/desktop/fonts/noto-sans-linear-a/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansTagbanwa-OFL.txt,userland/desktop/fonts/noto-sans-tagbanwa/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansLepcha-OFL.txt,userland/desktop/fonts/noto-sans-lepcha/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansInscriptionalPahlavi-OFL.txt,userland/desktop/fonts/noto-sans-inscriptional-pahlavi/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansBalinese-OFL.txt,userland/desktop/fonts/noto-sans-balinese/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansEgyptianHieroglyphs-OFL.txt,userland/desktop/fonts/noto-sans-egyptian-hieroglyphs/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansTamil-OFL.txt,userland/desktop/fonts/noto-sans-tamil/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansTelugu-OFL.txt,userland/desktop/fonts/noto-sans-telugu/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansGujarati-OFL.txt,userland/desktop/fonts/noto-sans-gujarati/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansGurmukhi-OFL.txt,userland/desktop/fonts/noto-sans-gurmukhi/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansMalayalam-OFL.txt,userland/desktop/fonts/noto-sans-malayalam/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansSinhala-OFL.txt,userland/desktop/fonts/noto-sans-sinhala/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/keiland-fonts/NotoSansOriya-OFL.txt,userland/desktop/fonts/noto-sans-oriya/LICENSE.txt))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/noto-color-emoji/OFL-1.1.txt,userland/desktop/fonts/noto-color-emoji/LICENSE.txt))

# The license of libbrotli's parts from RFC 7932.
$(eval $(call KEILAND_LINUX_DATA,share/licenses/libbrotli/RFC7932-BSD-2-Clause,userland/desktop/libbrotli/RFC7932-BSD-2-Clause))

# The license of libzstd's tables from RFC 8878.
$(eval $(call KEILAND_LINUX_DATA,share/licenses/libzstd/RFC8878-BSD-2-Clause,userland/base/libzstd/RFC8878-BSD-2-Clause))

# The licenses of the browser engine's tables and of zedBSD itself.
$(eval $(call KEILAND_LINUX_DATA,share/licenses/browser/WHATWG-entities,userland/base/licenses/browser/WHATWG-entities))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/browser/WHATWG-encoding,userland/base/licenses/browser/WHATWG-encoding))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/browser/W3C-MathML-Core,userland/base/licenses/browser/W3C-MathML-Core))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/browser/Unicode-License-V3,userland/base/licenses/browser/Unicode-License-V3))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/browser/Public-Suffix-List-MPL-2.0,userland/base/licenses/browser/Public-Suffix-List-MPL-2.0))
$(eval $(call KEILAND_LINUX_DATA,share/licenses/zedbsd/LICENSE,LICENSE))

# On arm64 clang compiles the H.264 decoder's NEON code with its <arm_neon.h>, whose permission notice goes with it
# (gcc's header asks for none).
MIKUSCAPE_LINUX_NEON_LICENSE :=
ifneq ($(MIKUSCAPE_LINUX_CC_IS_CLANG),)
ifneq ($(filter aarch64-% arm64-%,$(shell $(CC) -dumpmachine 2>/dev/null)),)
MIKUSCAPE_LINUX_NEON_LICENSE := libmedia/arm_neon-LICENSE
$(eval $(call KEILAND_LINUX_DATA,share/licenses/libmedia/arm_neon-LICENSE,userland/desktop/libmedia/arm_neon-LICENSE))
endif
endif

# The list of libkeiland's own files, to see which the layer leaves out.
include userland/desktop/libkeiland/sources.mk

# The lists of the browser's engine and of the program.
include userland/desktop/libbrowser/sources.mk
include userland/desktop/libmedia/sources.mk
include userland/desktop/libwebp/sources.mk
include userland/desktop/libwoff/sources.mk
include userland/desktop/libbrotli/sources.mk
include userland/base/libzstd/sources.mk
include userland/base/libcrypto/sources.mk
include userland/base/libssl/sources.mk
include userland/desktop/browser/sources.mk

# The engine files of zedBSD that the host cannot build.
MIKUSCAPE_LINUX_ENGINE_EXCLUDED :=
# The media, WebP, TLS and crypto code is built into the engine's library; its version script
# lets only the engine's own calls out.
MIKUSCAPE_LINUX_ENGINE_SOURCES := $(filter-out $(MIKUSCAPE_LINUX_ENGINE_EXCLUDED), \
	$(LIBBROWSER_SOURCES) $(LIBMEDIA_SOURCES) $(LIBWEBP_SOURCES) $(LIBWOFF_SOURCES) $(LIBBROTLI_SOURCES) $(LIBZSTD_SOURCES) \
	$(LIBCRYPTO_SOURCES) $(LIBCRYPTO_POSIX_SOURCES) $(LIBSSL_SOURCES))
$(eval $(call KEILAND_LINUX_LIBRARY,browser,libbrowser.so,$(MIKUSCAPE_LINUX_ENGINE_SOURCES) $(LIBBROWSER_WEBGL_SOURCES), \
	libtruetype.so libjpeg.so libpng.so libz.so libgif.so libvulkan.so.1 libzed-egl.so libzed-gles.so, \
	-lm -ldl -lpthread,userland/desktop/libbrowser/exports.map))

# The engine reads the kernel's uapi headers and zedBSD's Vulkan extension header, which reads
# the Vulkan headers of the host beside it.
MIKUSCAPE_LINUX_UAPI_HEADERS := $(shell find include/uapi -type f -name '*.h')
MIKUSCAPE_LINUX_HEADER_COPIES := $(patsubst include/%,$(MIKUSCAPE_LINUX_BUILD)/include/%,$(MIKUSCAPE_LINUX_UAPI_HEADERS)) \
	$(MIKUSCAPE_LINUX_BUILD)/include/vulkan/vulkan_zedbsd.h \
	$(MIKUSCAPE_LINUX_BUILD)/include/vulkan/vulkan_core.h \
	$(MIKUSCAPE_LINUX_BUILD)/include/vulkan/vk_platform.h

$(MIKUSCAPE_LINUX_BUILD)/include/uapi/%: include/uapi/%
	@mkdir -p $(dir $@)
	cp $< $@

$(MIKUSCAPE_LINUX_BUILD)/include/vulkan/vulkan_zedbsd.h: include/libc/vulkan/vulkan_zedbsd.h
	@mkdir -p $(dir $@)
	cp $< $@

$(MIKUSCAPE_LINUX_BUILD)/include/vulkan/%.h: /usr/include/vulkan/%.h
	@mkdir -p $(dir $@)
	cp $< $@

MIKUSCAPE_LINUX_ENGINE_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_LINUX_BUILD)/obj/%.o,$(MIKUSCAPE_LINUX_ENGINE_SOURCES))
# WebGL's layer is in the library but not in that list: the host tests that link the engine's objects link no EGL.
MIKUSCAPE_LINUX_WEBGL_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_LINUX_BUILD)/obj/%.o,$(LIBBROWSER_WEBGL_SOURCES))
# gcc cannot see through some of the engine's initialisation; clang rejects the option.
MIKUSCAPE_LINUX_ENGINE_WARNINGS := $(if $(MIKUSCAPE_LINUX_CC_IS_CLANG),,-Wno-maybe-uninitialized)
$(MIKUSCAPE_LINUX_ENGINE_OBJECTS) $(MIKUSCAPE_LINUX_WEBGL_OBJECTS): KEILAND_LINUX_CPPFLAGS += -Iuserland/desktop/libbrowser -Iuserland/desktop/browser -Iuserland/desktop/libmedia
$(MIKUSCAPE_LINUX_ENGINE_OBJECTS) $(MIKUSCAPE_LINUX_WEBGL_OBJECTS): KEILAND_LINUX_CFLAGS += $(MIKUSCAPE_LINUX_ENGINE_WARNINGS)
# Sums of a page's extreme lengths wrap, as in the engine's own Makefile (a sanitizer's build tells of them instead).
$(MIKUSCAPE_LINUX_ENGINE_OBJECTS) $(MIKUSCAPE_LINUX_WEBGL_OBJECTS): KEILAND_LINUX_CFLAGS += $(if $(MIKUSCAPE_LINUX_SANITIZE),,-fwrapv)
# LIBBROWSER_HEAP=old builds the engine with the heap of vm/heap.c; new, which it is without it, with the one of vm/cell.h.
ifneq ($(LIBBROWSER_HEAP),old)
$(MIKUSCAPE_LINUX_ENGINE_OBJECTS) $(MIKUSCAPE_LINUX_WEBGL_OBJECTS): KEILAND_LINUX_CPPFLAGS += -DVM_HEAP_NEW=1
endif
$(MIKUSCAPE_LINUX_ENGINE_OBJECTS): | $(MIKUSCAPE_LINUX_HEADER_COPIES)
$(MIKUSCAPE_LINUX_WEBGL_OBJECTS): | $(MIKUSCAPE_LINUX_HEADER_COPIES) $(LIBEGL_LINUX_HEADER_COPIES)

# The program; its entry sets the host's allocator up, then calls the one the POSIX systems share under another name.
MIKUSCAPE_LINUX_PROGRAM_SOURCES := $(KEILAND_BROWSER_SOURCES) apps/browser/linux/start.c
$(MIKUSCAPE_LINUX_BUILD)/obj/userland/desktop/browser/main-posix.o: KEILAND_LINUX_CPPFLAGS += -Dmain=browser_posix_main
$(eval $(call KEILAND_LINUX_PROGRAM,browser,bin,$(MIKUSCAPE_LINUX_PROGRAM_SOURCES), \
	libbrowser.so libkeiland.so libvulkan.so.1 libwayland-client.so libz.so,-lm -lpthread))
KEILAND_LINUX_CPPFLAGS_userland_desktop_browser_ := -Iuserland/desktop/browser
KEILAND_LINUX_CPPFLAGS_userland_desktop_browser_shell_ := -Iuserland/desktop/browser
$(patsubst %.c,$(MIKUSCAPE_LINUX_BUILD)/obj/%.o,$(MIKUSCAPE_LINUX_PROGRAM_SOURCES)): | $(MIKUSCAPE_LINUX_HEADER_COPIES)

# The commit the About card says (shell/about.c): only about.o takes it, and it is compiled again when the commit changes.
MIKUSCAPE_LINUX_COMMIT := $(or $(ZEDBSD_GIT_COMMIT),$(shell git rev-parse --short=10 HEAD 2>/dev/null),unknown)
MIKUSCAPE_LINUX_ABOUT_OBJECT := $(MIKUSCAPE_LINUX_BUILD)/obj/$(KEILAND_BROWSER_DIR)/shell/about.o
.PHONY: MIKUSCAPE_LINUX_FORCE
$(MIKUSCAPE_LINUX_BUILD)/build-commit: MIKUSCAPE_LINUX_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(MIKUSCAPE_LINUX_COMMIT)' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi
$(MIKUSCAPE_LINUX_ABOUT_OBJECT): $(MIKUSCAPE_LINUX_BUILD)/build-commit
$(MIKUSCAPE_LINUX_ABOUT_OBJECT): private KEILAND_LINUX_CPPFLAGS += -DSHELL_BUILD_COMMIT=\"$(MIKUSCAPE_LINUX_COMMIT)\"

# The heap the engine's objects were built with (LIBBROWSER_HEAP): all of them are built again for the other one, for their structures differ.
# A header beside the build's headers lets any host test compiled against them fail at compile time if its VM_HEAP_NEW disagrees.
$(MIKUSCAPE_LINUX_BUILD)/engine-heap: MIKUSCAPE_LINUX_FORCE
	@mkdir -p $(dir $@) $(MIKUSCAPE_LINUX_BUILD)/include
	@printf '%s\n' '$(if $(filter old,$(LIBBROWSER_HEAP)),old,new)' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi
	@printf '#define VM_HEAP_BUILT_NEW %s\n' '$(if $(filter old,$(LIBBROWSER_HEAP)),0,1)' > $(MIKUSCAPE_LINUX_BUILD)/include/browser-heap-stamp.h.tmp
	@if cmp -s $(MIKUSCAPE_LINUX_BUILD)/include/browser-heap-stamp.h.tmp $(MIKUSCAPE_LINUX_BUILD)/include/browser-heap-stamp.h; then rm -f $(MIKUSCAPE_LINUX_BUILD)/include/browser-heap-stamp.h.tmp; else mv -f $(MIKUSCAPE_LINUX_BUILD)/include/browser-heap-stamp.h.tmp $(MIKUSCAPE_LINUX_BUILD)/include/browser-heap-stamp.h; fi
$(MIKUSCAPE_LINUX_ENGINE_OBJECTS) $(MIKUSCAPE_LINUX_WEBGL_OBJECTS): $(MIKUSCAPE_LINUX_BUILD)/engine-heap

$(eval $(call KEILAND_LINUX_DATA,share/browser/start.html,$(KEILAND_BROWSER_DIR)/data/start.html))
$(eval $(call KEILAND_LINUX_DATA,share/browser/about.html,$(KEILAND_BROWSER_DIR)/data/about.html))
$(eval $(call KEILAND_LINUX_DATA,share/browser/text.html,$(KEILAND_BROWSER_DIR)/data/text.html))

MIKUSCAPE_LINUX_FONTS := $(addprefix $(MIKUSCAPE_LINUX_BUILD)/share/fonts/,keiland.ttf keiland-bold.ttf keiland-mono.ttf \
	keiland-fallback-mono.ttf keiland-fallback.ttf keiland-fallback-ja.ttf keiland-emoji.ttf \
	keiland-arabic.ttf keiland-hebrew.ttf keiland-thai.ttf keiland-hangul.ttf keiland-symbols2.ttf \
	keiland-symbols.ttf keiland-math.ttf keiland-latin.ttf keiland-yi.ttf \
	keiland-devanagari.ttf keiland-bengali.ttf keiland-kannada.ttf keiland-canadian.ttf keiland-tibetan.ttf \
	keiland-armenian.ttf keiland-georgian.ttf keiland-ethiopic.ttf keiland-lao.ttf keiland-thaana.ttf \
	keiland-cham.ttf keiland-batak.ttf keiland-tai-viet.ttf keiland-tai-le.ttf keiland-vai.ttf \
	keiland-linear-a.ttf keiland-tagbanwa.ttf keiland-lepcha.ttf keiland-pahlavi.ttf keiland-balinese.ttf \
	keiland-egyptian.ttf \
	keiland-tamil.ttf keiland-telugu.ttf keiland-gujarati.ttf keiland-gurmukhi.ttf keiland-malayalam.ttf \
	keiland-sinhala.ttf keiland-oriya.ttf)
MIKUSCAPE_LINUX_FONT_LICENSES := $(addprefix $(MIKUSCAPE_LINUX_BUILD)/share/licenses/keiland-fonts/, \
	Mahora-LICENSE.txt JetBrainsMono-OFL.txt DroidSansFallback-LICENSE.txt VL-Gothic-LICENSE.txt \
	NotoSansArabic-OFL.txt NotoSansHebrew-OFL.txt NotoSansThai-OFL.txt GothicA1-OFL.txt NotoSansSymbols2-OFL.txt \
	NotoSansSymbols-OFL.txt NotoSansMath-OFL.txt NotoSans-OFL.txt NotoSansYi-OFL.txt \
	NotoSansDevanagari-OFL.txt NotoSansBengali-OFL.txt NotoSansKannada-OFL.txt \
	NotoSansCanadianAboriginal-OFL.txt NotoSerifTibetan-OFL.txt \
	NotoSansArmenian-OFL.txt NotoSansGeorgian-OFL.txt NotoSansEthiopic-OFL.txt \
	NotoSansLao-OFL.txt NotoSansThaana-OFL.txt \
	NotoSansCham-OFL.txt NotoSansBatak-OFL.txt NotoSansTaiViet-OFL.txt NotoSansTaiLe-OFL.txt \
	NotoSansVai-OFL.txt NotoSansLinearA-OFL.txt NotoSansTagbanwa-OFL.txt NotoSansLepcha-OFL.txt \
	NotoSansInscriptionalPahlavi-OFL.txt NotoSansBalinese-OFL.txt NotoSansEgyptianHieroglyphs-OFL.txt \
	NotoSansTamil-OFL.txt NotoSansTelugu-OFL.txt NotoSansGujarati-OFL.txt NotoSansGurmukhi-OFL.txt \
	NotoSansMalayalam-OFL.txt NotoSansSinhala-OFL.txt NotoSansOriya-OFL.txt) \
	$(MIKUSCAPE_LINUX_BUILD)/share/licenses/noto-color-emoji/OFL-1.1.txt
MIKUSCAPE_LINUX_CODE_LICENSES := $(addprefix $(MIKUSCAPE_LINUX_BUILD)/share/licenses/, \
	libbrotli/RFC7932-BSD-2-Clause \
	libzstd/RFC8878-BSD-2-Clause \
	browser/WHATWG-entities \
	browser/WHATWG-encoding \
	browser/W3C-MathML-Core \
	browser/Unicode-License-V3 \
	browser/Public-Suffix-List-MPL-2.0 \
	zedbsd/LICENSE \
	$(MIKUSCAPE_LINUX_NEON_LICENSE))

.PHONY: all keiland browser gles-host keiland-objects flags print-keiland-excluded print-browser-excluded clean

all: keiland browser

keiland: $(MIKUSCAPE_LINUX_BUILD)/lib/libkeiland.so $(MIKUSCAPE_LINUX_BUILD)/bin/kuidemo $(MIKUSCAPE_LINUX_FONTS) \
	$(MIKUSCAPE_LINUX_FONT_LICENSES)

browser: $(MIKUSCAPE_LINUX_BUILD)/lib/libbrowser.so $(MIKUSCAPE_LINUX_BUILD)/bin/browser \
	$(MIKUSCAPE_LINUX_BUILD)/libexec/keiland-pdf \
	$(addprefix $(MIKUSCAPE_LINUX_BUILD)/share/browser/,start.html about.html text.html) $(MIKUSCAPE_LINUX_FONTS) \
	$(MIKUSCAPE_LINUX_FONT_LICENSES) $(MIKUSCAPE_LINUX_CODE_LICENSES)

# zedBSD's EGL and OpenGL ES, with the Vulkan and Wayland libraries they link, for programs and tests of the host.
gles-host: $(MIKUSCAPE_LINUX_BUILD)/lib/libzed-egl.so $(MIKUSCAPE_LINUX_BUILD)/lib/libzed-gles.so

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
	@$(if $(strip $(MIKUSCAPE_LINUX_ENGINE_EXCLUDED)),printf '%s\n' $(MIKUSCAPE_LINUX_ENGINE_EXCLUDED))

# Removes this build's output only; refuses an output directory that is empty, the root or build itself.
clean:
	@case "$(MIKUSCAPE_LINUX_BUILD)" in ""|/|.|build|build/|./build) echo "refusing to clean '$(MIKUSCAPE_LINUX_BUILD)'"; exit 1;; esac
	rm -rf -- "$(MIKUSCAPE_LINUX_BUILD)"

endif
