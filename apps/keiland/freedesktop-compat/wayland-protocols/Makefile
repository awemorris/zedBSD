# zedBSD: wayland-protocols (external release tarball).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# wayland-protocols is MIT-licensed protocol descriptions (XML) and stays
# outside the source tree: only this Makefile, its patch and the recorded
# archive identity live here.  It is build-time data: the GTK port's build
# finds the XML through wayland-protocols.pc and generates its own protocol
# code from it, so nothing of it goes into the image.
#
# This Makefile stands alone.  It fetches the release, checks its size and
# SHA-256, unpacks and patches it, runs Meson and stages the install:
#
#   make -C apps/keiland/freedesktop-compat/wayland-protocols [PLATFORM=x86_64]
#
# The work trees are build/packages-<arch>/wayland-protocols/{src,build,stage}
# and the archive goes to build/distfiles.  Nothing is compiled, so the build
# machine's Meson does the whole job and no cross environment is needed.
# Other targets: wayland-protocols-download (the archive only) and
# wayland-protocols-source (the patched tree).

.DEFAULT_GOAL := wayland-protocols

WAYLAND_PROTOCOLS_MAKEFILE := $(abspath $(lastword $(MAKEFILE_LIST)))
WAYLAND_PROTOCOLS_DIR := $(patsubst %/,%,$(dir $(WAYLAND_PROTOCOLS_MAKEFILE)))
REPO_ROOT := $(abspath $(WAYLAND_PROTOCOLS_DIR)/../../../..)

# The platform, and its architecture from the platform's defaults.
PLATFORM ?= x86_64
ARCHITECTURE ?= $(strip $(shell sed -n 's/^override ARCHITECTURE *:= *//p' \
	'$(REPO_ROOT)/mk/platform-$(PLATFORM)/defaults.mk' 2>/dev/null))

# A platform without defaults names no architecture, and the work trees need one.
ifeq ($(strip $(ARCHITECTURE)),)
$(error no architecture: PLATFORM=$(PLATFORM) has no mk/platform-$(PLATFORM)/defaults.mk, or pass ARCHITECTURE=)
endif

MESON ?= meson
NINJA ?= ninja
CURL ?= curl --fail --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5
SHA256SUM ?= sha256sum
BUILD_JOBS ?= 4

# 1.49 was the latest release when recorded.  Size and digest are the
# upstream bytes as measured; they match the published SHA-256 and the
# archive's signature was checked.
WAYLAND_PROTOCOLS_VERSION := 1.49
WAYLAND_PROTOCOLS_ROOT := wayland-protocols-1.49
WAYLAND_PROTOCOLS_ARCHIVE := wayland-protocols-1.49.tar.xz
WAYLAND_PROTOCOLS_URL := https://gitlab.freedesktop.org/-/project/2891/uploads/7ed597f0cad076a17fe36f8860596f8c/wayland-protocols-1.49.tar.xz
WAYLAND_PROTOCOLS_SIZE := 150612
WAYLAND_PROTOCOLS_SHA256 := ec4c8f74942d6dff7ace8b4ce4764f0ef9ff618a935d974ea77edee2ad240b14
WAYLAND_PROTOCOLS_PATCH_LEVEL := zedbsd1
WAYLAND_PROTOCOLS_PATCHES := \
	$(WAYLAND_PROTOCOLS_DIR)/patches/0001-make-enum-headers-only-with-scanner-1-24.patch

# ---------------------------------------------------------------- source

# The archive does not depend on the architecture, so every build shares one
# distfiles directory; the work trees are per architecture.
WAYLAND_PROTOCOLS_DISTFILE := $(REPO_ROOT)/build/distfiles/$(WAYLAND_PROTOCOLS_ARCHIVE)
WAYLAND_PROTOCOLS_WORKDIR := $(REPO_ROOT)/build/packages-$(ARCHITECTURE)/wayland-protocols
WAYLAND_PROTOCOLS_SRCDIR := $(WAYLAND_PROTOCOLS_WORKDIR)/src
WAYLAND_PROTOCOLS_BUILDDIR := $(WAYLAND_PROTOCOLS_WORKDIR)/build
WAYLAND_PROTOCOLS_STAGEDIR := $(WAYLAND_PROTOCOLS_WORKDIR)/stage

# The stamp names the version and the patch level, so a changed declaration
# extracts the tree again.
WAYLAND_PROTOCOLS_SRCSTAMP := \
	$(WAYLAND_PROTOCOLS_SRCDIR)/.zedbsd-source-$(WAYLAND_PROTOCOLS_VERSION)-$(WAYLAND_PROTOCOLS_PATCH_LEVEL)

# Fetching is the only step that uses the network.  The download is checked
# (size, SHA-256, and that every member is under the release directory)
# before it gets its real name, so a partial or wrong file is never taken for
# the archive.
$(WAYLAND_PROTOCOLS_DISTFILE):
	@mkdir -p '$(dir $@)'
	$(CURL) --output '$@.tmp' '$(WAYLAND_PROTOCOLS_URL)'
	@test "$$(wc -c < '$@.tmp' | tr -d '[:space:]')" = '$(WAYLAND_PROTOCOLS_SIZE)' || \
		{ echo 'wayland-protocols: the archive is not $(WAYLAND_PROTOCOLS_SIZE) bytes' >&2; exit 1; }
	@test "$$($(SHA256SUM) '$@.tmp' | awk '{print $$1}')" = '$(WAYLAND_PROTOCOLS_SHA256)' || \
		{ echo 'wayland-protocols: the archive SHA-256 does not match' >&2; exit 1; }
	@tar -tf '$@.tmp' | awk -v root='$(WAYLAND_PROTOCOLS_ROOT)' \
		'index($$0, root "/") != 1 { bad = 1 } END { exit bad }' || \
		{ echo 'wayland-protocols: the archive has members outside $(WAYLAND_PROTOCOLS_ROOT)' >&2; exit 1; }
	@mv '$@.tmp' '$@'

# The tree is made beside its place and moved there once every patch has
# applied, so a half-patched tree is never reachable.  The archive is checked
# again here: it may have been put in the directory by hand.
$(WAYLAND_PROTOCOLS_SRCSTAMP): $(WAYLAND_PROTOCOLS_DISTFILE) $(WAYLAND_PROTOCOLS_PATCHES)
	@test "$$(wc -c < '$<' | tr -d '[:space:]')" = '$(WAYLAND_PROTOCOLS_SIZE)' && \
		test "$$($(SHA256SUM) '$<' | awk '{print $$1}')" = '$(WAYLAND_PROTOCOLS_SHA256)' || \
		{ echo 'wayland-protocols: $< does not match its recorded size and SHA-256' >&2; exit 1; }
	@rm -rf '$(WAYLAND_PROTOCOLS_WORKDIR)/extract' '$(WAYLAND_PROTOCOLS_SRCDIR)'
	@mkdir -p '$(WAYLAND_PROTOCOLS_WORKDIR)/extract'
	tar -xf '$<' -C '$(WAYLAND_PROTOCOLS_WORKDIR)/extract'
	@for patch in $(WAYLAND_PROTOCOLS_PATCHES); do \
		patch -p1 -s -d '$(WAYLAND_PROTOCOLS_WORKDIR)/extract/$(WAYLAND_PROTOCOLS_ROOT)' < "$$patch" || exit 1; \
	done
	@mv '$(WAYLAND_PROTOCOLS_WORKDIR)/extract/$(WAYLAND_PROTOCOLS_ROOT)' '$(WAYLAND_PROTOCOLS_SRCDIR)'
	@rm -rf '$(WAYLAND_PROTOCOLS_WORKDIR)/extract'
	@touch '$@'

.PHONY: wayland-protocols-download wayland-protocols-source
wayland-protocols-download: $(WAYLAND_PROTOCOLS_DISTFILE)
	@:
wayland-protocols-source: $(WAYLAND_PROTOCOLS_SRCSTAMP)
	@:

# ---------------------------------------------------------------- build

# Meson; nothing is compiled.  The tests, which would compile every
# protocol's generated code, are off, and patch 0001 leaves out the enum
# headers the build machine's wayland-scanner 1.23 cannot make from this
# release's XML (GTK does not use them).  The stage holds the XML under
# usr/share/wayland-protocols and the .pc file under usr/share/pkgconfig,
# which a package that builds against this one finds through its
# pkg-config path.
WAYLAND_PROTOCOLS_MESON_OPTIONS := -Dtests=false

WAYLAND_PROTOCOLS_CONFIGURED := $(WAYLAND_PROTOCOLS_BUILDDIR)/.zedbsd-configured
WAYLAND_PROTOCOLS_STAGED := $(WAYLAND_PROTOCOLS_STAGEDIR)/.zedbsd-staged
WAYLAND_PROTOCOLS_CHECKED := $(WAYLAND_PROTOCOLS_STAGEDIR)/.zedbsd-checked
WAYLAND_PROTOCOLS_PC := $(WAYLAND_PROTOCOLS_STAGEDIR)/usr/share/pkgconfig/wayland-protocols.pc
WAYLAND_PROTOCOLS_XDG_SHELL := \
	$(WAYLAND_PROTOCOLS_STAGEDIR)/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml

# A changed option or source configures the tree again from nothing, so no
# option survives from an earlier configuration.
$(WAYLAND_PROTOCOLS_CONFIGURED): $(WAYLAND_PROTOCOLS_SRCSTAMP) $(WAYLAND_PROTOCOLS_MAKEFILE)
	@rm -rf '$(WAYLAND_PROTOCOLS_BUILDDIR)'
	$(MESON) setup '$(WAYLAND_PROTOCOLS_BUILDDIR)' '$(WAYLAND_PROTOCOLS_SRCDIR)' \
		--prefix=/usr --libdir=lib --buildtype=release --wrap-mode=nodownload \
		$(WAYLAND_PROTOCOLS_MESON_OPTIONS)
	@touch '$@'

# The stage is replaced as a whole, so nothing from an earlier install stays.
$(WAYLAND_PROTOCOLS_STAGED): $(WAYLAND_PROTOCOLS_CONFIGURED)
	@rm -rf '$(WAYLAND_PROTOCOLS_STAGEDIR)'
	$(NINJA) -C '$(WAYLAND_PROTOCOLS_BUILDDIR)' -j $(BUILD_JOBS)
	$(MESON) install -C '$(WAYLAND_PROTOCOLS_BUILDDIR)' --no-rebuild --quiet \
		--destdir '$(WAYLAND_PROTOCOLS_STAGEDIR)'
	@touch '$@'

# Checks that the stage has the .pc file of the release and the XML GTK's
# build asks for first.
$(WAYLAND_PROTOCOLS_CHECKED): $(WAYLAND_PROTOCOLS_STAGED)
	@grep -qx 'Version: $(WAYLAND_PROTOCOLS_VERSION)' '$(WAYLAND_PROTOCOLS_PC)'
	@test -f '$(WAYLAND_PROTOCOLS_XDG_SHELL)'
	@touch '$@'

.PHONY: wayland-protocols
wayland-protocols: $(WAYLAND_PROTOCOLS_CHECKED)
	@:
