# zedBSD: FFmpeg's libraries for playing audio and video (external release tarball).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# FFmpeg stays outside the source tree: only this Makefile and the recorded
# archive identity live here.  It is built as LGPL 2.1 or later: no
# --enable-gpl, --enable-version3 or --enable-nonfree, and --disable-autodetect
# so that nothing on the build machine is linked in.  The libraries are shared,
# so a user can replace them (the LGPL's relinking).
#
# The package is named after libavcodec, the decoders; it builds what a player
# needs with it: libavutil, libswresample (audio conversion), libavcodec,
# libavformat (containers) and libswscale (pixel conversion).
#
# This Makefile stands alone.  It fetches the release, checks its size and
# SHA-256, unpacks it, runs FFmpeg's own configure with the cross environment
# and stages the install:
#
#   make -C apps/keiland/freedesktop-compat/libavcodec [PLATFORM=x86_64] -j4
#
# The cross environment (compiler wrappers for the platform, with the sysroot's
# link contract) is made by `make PLATFORM=<platform> cross-env` in the
# repository root; this Makefile only reads build/<platform>/cross/environment.sh.
# The work trees are build/packages-<arch>/libavcodec/{src,build,stage} and the
# archive goes to build/distfiles.  Other targets: libavcodec-download (the
# archive only) and libavcodec-source (the unpacked tree).

.DEFAULT_GOAL := libavcodec

LIBAVCODEC_MAKEFILE := $(abspath $(lastword $(MAKEFILE_LIST)))
LIBAVCODEC_DIR := $(patsubst %/,%,$(dir $(LIBAVCODEC_MAKEFILE)))
REPO_ROOT := $(abspath $(LIBAVCODEC_DIR)/../../../..)

# The platform, and its architecture from the platform's defaults.
PLATFORM ?= x86_64
ARCHITECTURE ?= $(strip $(shell sed -n 's/^override ARCHITECTURE *:= *//p' \
	'$(REPO_ROOT)/mk/platform-$(PLATFORM)/defaults.mk' 2>/dev/null))

# A platform without defaults names no architecture, and the work trees need one.
ifeq ($(strip $(ARCHITECTURE)),)
$(error no architecture: PLATFORM=$(PLATFORM) has no mk/platform-$(PLATFORM)/defaults.mk, or pass ARCHITECTURE=)
endif

PYTHON ?= /usr/bin/python3
CURL ?= curl --fail --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5
SHA256SUM ?= sha256sum

# 9.0.2 was the latest release when recorded (2026-10-05).  Size and digest are
# the upstream bytes as measured; the archive's signature
# (ffmpeg-9.0.2.tar.xz.asc) was good with the FFmpeg release signing key,
# FCF9 86EA 15E6 E293 A564 4F10 B432 2F04 D676 58D8.  There is no patch.
LIBAVCODEC_VERSION := 9.0.2
LIBAVCODEC_ROOT := ffmpeg-9.0.2
LIBAVCODEC_ARCHIVE := ffmpeg-9.0.2.tar.xz
LIBAVCODEC_URL := https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz
LIBAVCODEC_SIZE := 12040788
LIBAVCODEC_SHA256 := 8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e

# ---------------------------------------------------------------- source

# The archive does not depend on the architecture, so every build shares one
# distfiles directory; the work trees are per architecture.
LIBAVCODEC_DISTFILE := $(REPO_ROOT)/build/distfiles/$(LIBAVCODEC_ARCHIVE)
LIBAVCODEC_WORKDIR := $(REPO_ROOT)/build/packages-$(ARCHITECTURE)/libavcodec
LIBAVCODEC_SRCDIR := $(LIBAVCODEC_WORKDIR)/src
LIBAVCODEC_BUILDDIR := $(LIBAVCODEC_WORKDIR)/build
LIBAVCODEC_STAGEDIR := $(LIBAVCODEC_WORKDIR)/stage

# The stamp names the version, so a changed declaration extracts the tree again.
LIBAVCODEC_SRCSTAMP := $(LIBAVCODEC_SRCDIR)/.zedbsd-source-$(LIBAVCODEC_VERSION)

# Fetching is the only step that uses the network.  The download is checked
# (size, SHA-256, and that every member is under the release directory)
# before it gets its real name, so a partial or wrong file is never taken for
# the archive.
$(LIBAVCODEC_DISTFILE):
	@mkdir -p '$(dir $@)'
	$(CURL) --output '$@.tmp' '$(LIBAVCODEC_URL)'
	@test "$$(wc -c < '$@.tmp' | tr -d '[:space:]')" = '$(LIBAVCODEC_SIZE)' || \
		{ echo 'libavcodec: the archive is not $(LIBAVCODEC_SIZE) bytes' >&2; exit 1; }
	@test "$$($(SHA256SUM) '$@.tmp' | awk '{print $$1}')" = '$(LIBAVCODEC_SHA256)' || \
		{ echo 'libavcodec: the archive SHA-256 does not match' >&2; exit 1; }
	@tar -tf '$@.tmp' | awk -v root='$(LIBAVCODEC_ROOT)' \
		'index($$0, root "/") != 1 { bad = 1 } END { exit bad }' || \
		{ echo 'libavcodec: the archive has members outside $(LIBAVCODEC_ROOT)' >&2; exit 1; }
	@mv '$@.tmp' '$@'

# The tree is made beside its place and moved there once it is whole, so a
# half-extracted tree is never reachable.  The archive is checked again here:
# it may have been put in the directory by hand.
$(LIBAVCODEC_SRCSTAMP): $(LIBAVCODEC_DISTFILE)
	@test "$$(wc -c < '$<' | tr -d '[:space:]')" = '$(LIBAVCODEC_SIZE)' && \
		test "$$($(SHA256SUM) '$<' | awk '{print $$1}')" = '$(LIBAVCODEC_SHA256)' || \
		{ echo 'libavcodec: $< does not match its recorded size and SHA-256' >&2; exit 1; }
	@rm -rf '$(LIBAVCODEC_WORKDIR)/extract' '$(LIBAVCODEC_SRCDIR)'
	@mkdir -p '$(LIBAVCODEC_WORKDIR)/extract'
	tar -xf '$<' -C '$(LIBAVCODEC_WORKDIR)/extract'
	@mv '$(LIBAVCODEC_WORKDIR)/extract/$(LIBAVCODEC_ROOT)' '$(LIBAVCODEC_SRCDIR)'
	@rm -rf '$(LIBAVCODEC_WORKDIR)/extract'
	@touch '$@'

.PHONY: libavcodec-download libavcodec-source
libavcodec-download: $(LIBAVCODEC_DISTFILE)
	@:
libavcodec-source: $(LIBAVCODEC_SRCSTAMP)
	@:

# ---------------------------------------------------------------- cross environment

# The platform's build directory (the root build's, or BUILD= for another) and
# the cross environment the root build wrote into it.  Its stamp says the
# wrappers are current; without it nothing here can be configured.
LIBAVCODEC_BUILD := $(abspath $(if $(BUILD),$(BUILD),$(REPO_ROOT)/build/$(PLATFORM)))
LIBAVCODEC_CROSS_DIR := $(LIBAVCODEC_BUILD)/cross
LIBAVCODEC_CROSS_ENV := $(LIBAVCODEC_CROSS_DIR)/environment.sh
LIBAVCODEC_CROSS_STAMP := $(LIBAVCODEC_CROSS_DIR)/.zedbsd-cross-toolchain

$(LIBAVCODEC_CROSS_STAMP):
	@echo 'libavcodec: the cross environment is missing: run make PLATFORM=$(PLATFORM) cross-env in $(REPO_ROOT)' >&2
	@false

# ---------------------------------------------------------------- build

# The libraries, by their sonames, in the order they depend on each other.
LIBAVCODEC_LIBRARIES := libavutil.so.61 libswresample.so.7 libavcodec.so.63 libavformat.so.63 libswscale.so.10
LIBAVCODEC_CONFIGURED := $(LIBAVCODEC_BUILDDIR)/.zedbsd-configured
LIBAVCODEC_STAGED := $(LIBAVCODEC_STAGEDIR)/.zedbsd-staged
LIBAVCODEC_CHECK_DYNAMIC_ELF := $(REPO_ROOT)/mk/tools/check-dynamic-elf.py
LIBAVCODEC_LICENSES := $(LIBAVCODEC_SRCDIR)/COPYING.LGPLv2.1 $(LIBAVCODEC_SRCDIR)/LICENSE.md

# What is built, and why the rest is not:
#   the decoders, demuxers, parsers and bitstream filters (a player's), the file protocol, the pixel and sample
#   conversion;
#   no encoders or muxers (nothing here writes media), no filters (libavfilter) or devices (libavdevice), no network
#   protocols (a player of files), no hardware decoding (no VA-API here), no programs, no documentation, no debug
#   information;
#   target assembly stays for speed (x86 uses nasm; AArch64 uses the cross compiler).
# configure is told the cross tools by name; zedBSD is not one of its systems, so the target is "none" (ELF, POSIX
# threads are found by their probe).
LIBAVCODEC_ARCH := $(strip \
	$(if $(filter x86_64,$(ARCHITECTURE)),x86_64,\
	$(if $(filter i386,$(ARCHITECTURE)),x86_32,\
	$(if $(filter arm64,$(ARCHITECTURE)),aarch64,\
	$(if $(filter sparcv9,$(ARCHITECTURE)),sparc64,$(ARCHITECTURE))))))
LIBAVCODEC_ELF_MACHINE := $(if $(filter arm64,$(ARCHITECTURE)),aarch64,$(ARCHITECTURE))
LIBAVCODEC_CONFIGURE_OPTIONS := \
	--prefix=/usr --libdir=/usr/lib --shlibdir=/usr/lib --incdir=/usr/include \
	--enable-cross-compile --target-os=none --arch=$(LIBAVCODEC_ARCH) \
	--pkg-config=false $(if $(filter x86_64 x86_32,$(LIBAVCODEC_ARCH)),--x86asmexe=nasm) \
	--disable-autodetect --disable-gpl --disable-nonfree \
	--disable-static --enable-shared --enable-pic --enable-pthreads \
	--disable-programs --disable-doc --disable-debug --disable-stripping \
	--disable-encoders --disable-muxers --disable-hwaccels --disable-devices \
	--disable-avdevice --disable-avfilter --disable-network \
	--disable-protocols --enable-protocol=file \
	--disable-symver

# The loader does not read symbol versions (as for libpng and pcre2): the version scripts keep their global and
# local lists (only the av*, swr* and sws* names are exported) but lose their version names, so the libraries define
# no versions; --disable-symver above leaves out the versioned compatibility aliases.
LIBAVCODEC_VERSION_SCRIPT := VERSION_SCRIPT_POSTPROCESS_CMD="sed -e 's/^LIB[A-Z]*_[0-9][0-9]* *{/{/'"

# The options are read when the tree is configured, so this file is an input.
$(LIBAVCODEC_CONFIGURED): $(LIBAVCODEC_SRCSTAMP) \
	$(LIBAVCODEC_CROSS_STAMP) $(LIBAVCODEC_MAKEFILE)
	@rm -rf '$(LIBAVCODEC_BUILDDIR)'
	@mkdir -p '$(LIBAVCODEC_BUILDDIR)'
	cd '$(LIBAVCODEC_BUILDDIR)' && \
		. '$(LIBAVCODEC_CROSS_ENV)' && \
		'$(LIBAVCODEC_SRCDIR)/configure' \
			$(LIBAVCODEC_CONFIGURE_OPTIONS) \
			--cc="$$CC" --cxx="$$CXX" --ar="$$AR" --ranlib="$$RANLIB" \
			--nm="$$NM" --strip="$$STRIP"
	@grep -q '^License: LGPL version 2.1 or later' '$(LIBAVCODEC_BUILDDIR)/ffbuild/config.log' || \
		grep -q 'FFMPEG_LICENSE "LGPL version 2.1 or later"' '$(LIBAVCODEC_BUILDDIR)/config.h' || \
		{ echo 'libavcodec: the configuration is not LGPL 2.1 or later' >&2; exit 1; }
	@touch '$@'

# The stage is replaced as a whole, so nothing from an earlier install stays.
# The libraries are then checked to be ones the system's loader takes (machine,
# role, soname, the libraries they need).
$(LIBAVCODEC_STAGED): $(LIBAVCODEC_CONFIGURED)
	@rm -rf '$(LIBAVCODEC_STAGEDIR)'
	$(MAKE) -C '$(LIBAVCODEC_BUILDDIR)' $(LIBAVCODEC_VERSION_SCRIPT)
	$(MAKE) -C '$(LIBAVCODEC_BUILDDIR)' $(LIBAVCODEC_VERSION_SCRIPT) \
		DESTDIR='$(LIBAVCODEC_STAGEDIR)' install
	@$(PYTHON) '$(LIBAVCODEC_CHECK_DYNAMIC_ELF)' \
		--machine $(LIBAVCODEC_ELF_MACHINE) --role shared-library \
		--soname libavutil.so.61 --needed libc.so \
		'$(LIBAVCODEC_STAGEDIR)/usr/lib/libavutil.so.61'
	@$(PYTHON) '$(LIBAVCODEC_CHECK_DYNAMIC_ELF)' \
		--machine $(LIBAVCODEC_ELF_MACHINE) --role shared-library \
		--soname libavcodec.so.63 --needed libswresample.so.7 --needed libavutil.so.61 --needed libc.so \
		'$(LIBAVCODEC_STAGEDIR)/usr/lib/libavcodec.so.63'
	@touch '$@'

# The stage holds each library under its soname in usr/lib (the name the loader
# asks for) with the unversioned names the linker looks for, the headers under
# usr/include and the .pc files under usr/lib/pkgconfig.  The license texts are
# in the source tree (COPYING.LGPLv2.1 and LICENSE.md).
.PHONY: libavcodec
libavcodec: $(LIBAVCODEC_STAGED)
	@for file in $(LIBAVCODEC_LICENSES); do test -f "$$file" || exit 1; done
