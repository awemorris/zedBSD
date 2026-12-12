# zedBSD userland package: Chromium (external release tarball).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# Chromium is BSD-3-Clause (with third-party components under their own
# permissive/copyleft licences) and stays outside the source tree: only this
# Makefile, the recorded archive identity, GN/Rust target definitions and
# patches live here.

CHROMIUM_MAKEFILE := $(lastword $(MAKEFILE_LIST))
CHROMIUM_DIR := $(patsubst %/,%,$(dir $(CHROMIUM_MAKEFILE)))
include $(CHROMIUM_DIR)/../../base/package.mk
include $(CHROMIUM_DIR)/../external.mk

EXT_chromium_VERSION := 158.0.8127.65
EXT_chromium_ROOT := chromium-158.0.8127.65
EXT_chromium_ARCHIVE := chromium-158.0.8127.65.tar.xz
EXT_chromium_URL := https://commondatastorage.googleapis.com/chromium-browser-official/chromium-158.0.8127.65.tar.xz
EXT_chromium_SIZE := 4245264080
EXT_chromium_SHA256 := 0a208cde0fa39eb26fbbe62fa0c77bc2421869a2db374c196add5683c4b6129e
EXT_chromium_PATCH_LEVEL := zedbsd1
EXT_chromium_CACHE_REV := 1
EXT_chromium_PATCHES := $(sort $(wildcard $(abspath $(CHROMIUM_DIR))/patches/*.patch))

$(eval $(call EXTERNAL_SOURCE,chromium))

# The GN build directory: args.gn names this tree's compiler, sysroot and
# shared libraries, and is written again whenever the template or a patch
# changes.  The GN and Ninja are the ones the release archive carries and the
# build machine's.
CHROMIUM_GN := $(EXT_chromium_SRCDIR)/buildtools/linux64/gn
CHROMIUM_LLVM := $(patsubst %/,%,$(dir $(EXTERNAL_LLVM_BIN)))
CHROMIUM_TARGET_CPU := $(strip \
	$(if $(filter x86_64,$(ARCHITECTURE)),x64,\
	$(if $(filter arm64,$(ARCHITECTURE)),arm64,\
	$(if $(filter riscv64,$(ARCHITECTURE)),riscv64,))))
CHROMIUM_ARGS := $(EXT_chromium_BUILDDIR)/args.gn
CHROMIUM_TARGETS ?= chrome
CHROMIUM_GENERATED := $(EXT_chromium_BUILDDIR)/.zedbsd-gn-gen
CHROMIUM_BUILT := $(EXT_chromium_BUILDDIR)/.zedbsd-built
CHROMIUM_STAGE_DIR := $(EXT_chromium_STAGEDIR)/usr/lib/chromium
CHROMIUM_STAGED := $(EXT_chromium_STAGEDIR)/.zedbsd-staged
CHROMIUM_LICENSE := $(EXT_chromium_SRCDIR)/LICENSE
CHROMIUM_CACHE_TAG ?= rev-0
CHROMIUM_CACHE_REPO ?= awemorris/zedBSD
# The cache object's name carries EXT_chromium_CACHE_REV; an object is never
# written twice under one name.  Raise the revision before uploading a new
# archive for the same Chromium version.  The unversioned name is the one
# earlier uploads used; chromium-cached falls back to it until it is retired.
CHROMIUM_CACHE_BASEURL ?= https://pub-963f6fc4b65f454bbbe43eb2389d3a1b.r2.dev/cache
CHROMIUM_CACHE_ASSET := zedbsd-chromium-$(EXT_chromium_VERSION)-$(EXT_chromium_PATCH_LEVEL)-$(ARCHITECTURE)-r$(EXT_chromium_CACHE_REV).tar.gz
CHROMIUM_CACHE_URL ?= $(CHROMIUM_CACHE_BASEURL)/$(CHROMIUM_CACHE_ASSET)
CHROMIUM_CACHE_ARCHIVE := $(EXTERNAL_ROOT)/build/releases/$(CHROMIUM_CACHE_ASSET)
CHROMIUM_CACHE_LEGACY_ASSET := zedbsd-chromium-$(EXT_chromium_VERSION)-$(EXT_chromium_PATCH_LEVEL)-$(ARCHITECTURE).tar.gz
CHROMIUM_CACHE_LEGACY_URL ?= $(CHROMIUM_CACHE_BASEURL)/$(CHROMIUM_CACHE_LEGACY_ASSET)
CHROMIUM_CACHE_LEGACY_ARCHIVE := $(EXTERNAL_ROOT)/build/releases/$(CHROMIUM_CACHE_LEGACY_ASSET)
CHROMIUM_CACHE_STAMP := $(EXT_chromium_STAGEDIR)/.zedbsd-cache

CHROMIUM_RUNTIME_FILES := \
	chrome_100_percent.pak \
	chrome_200_percent.pak \
	icudtl.dat \
	resources.pak \
	snapshot_blob.bin

$(CHROMIUM_ARGS): $(CHROMIUM_DIR)/args.gn.in $(EXT_chromium_SRCSTAMP) $(CHROMIUM_MAKEFILE)
	@mkdir -p '$(EXT_chromium_BUILDDIR)'
	sed -e 's|@LLVM@|$(CHROMIUM_LLVM)|' \
		-e 's|@TARGET_CPU@|$(CHROMIUM_TARGET_CPU)|' \
		-e 's|@SYSROOT@|$(EXTERNAL_SYSROOT)|' \
		-e 's|@DYNAMIC@|$(EXTERNAL_DYNAMIC)|' \
		'$(CHROMIUM_DIR)/args.gn.in' > '$@.tmp'
	@mv '$@.tmp' '$@'

$(CHROMIUM_GENERATED): $(CHROMIUM_ARGS)
	cd '$(EXT_chromium_SRCDIR)' && '$(CHROMIUM_GN)' gen '$(EXT_chromium_BUILDDIR)' \
		--root-target=//chrome:chrome
	@touch '$@'

$(CHROMIUM_BUILT): $(CHROMIUM_GENERATED) | $(EXTERNAL_DYNAMIC)/libkeiland.so $(EXTERNAL_DYNAMIC)/libwayland-client.so $(EXTERNAL_DYNAMIC)/libvulkan.so
	$(EXTERNAL_NINJA_PROGRAM) -C '$(EXT_chromium_BUILDDIR)' -j $(BUILD_JOBS) \
		$(CHROMIUM_TARGETS)
	@touch '$@'

$(CHROMIUM_STAGED): $(CHROMIUM_BUILT)
	@rm -rf '$(EXT_chromium_STAGEDIR)'
	@mkdir -p '$(CHROMIUM_STAGE_DIR)/locales' '$(CHROMIUM_STAGE_DIR)/resources'
	cp -p '$(EXT_chromium_BUILDDIR)/chrome' '$(CHROMIUM_STAGE_DIR)/chrome'
	'$(EXTERNAL_LLVM_BIN)/llvm-strip' --strip-unneeded '$(CHROMIUM_STAGE_DIR)/chrome'
	@$(PYTHON) '$(EXTERNAL_CHECK_DYNAMIC_ELF)' \
		--machine $(ARCHITECTURE) --role application \
		--needed libkeiland.so --needed libvulkan.so --needed libwayland-client.so --needed libc.so \
		'$(CHROMIUM_STAGE_DIR)/chrome'
	@set -e; for f in $(CHROMIUM_RUNTIME_FILES); do \
		cp -p "$(EXT_chromium_BUILDDIR)/$$f" "$(CHROMIUM_STAGE_DIR)/$$f"; \
	done
	@set -e; for p in '$(EXT_chromium_BUILDDIR)'/locales/*.pak; do \
		case "$$p" in *_FEMININE.pak|*_MASCULINE.pak|*_NEUTER.pak) continue ;; esac; \
		cp -p "$$p" '$(CHROMIUM_STAGE_DIR)/locales/'; \
	done
	cp -a '$(EXT_chromium_BUILDDIR)/resources/.' '$(CHROMIUM_STAGE_DIR)/resources/'
	@touch '$@'

$(CHROMIUM_LICENSE): $(EXT_chromium_SRCSTAMP)
	@test -f '$@'

.PHONY: chromium chromium-gen chromium-build chromium-cached
chromium-gen: $(CHROMIUM_GENERATED)
	@:
chromium-build: $(CHROMIUM_BUILT)
	@:
chromium-cached:
	@set -e; \
	stamp="$$(cat '$(CHROMIUM_CACHE_STAMP)' 2>/dev/null || true)"; \
	if [ -f '$(CHROMIUM_STAGED)' ] && [ -f '$(CHROMIUM_LICENSE)' ] && \
	   { [ "$$stamp" = '$(CHROMIUM_CACHE_ASSET)' ] || \
	     [ "$$stamp" = '$(CHROMIUM_CACHE_LEGACY_ASSET)' ]; }; then \
		echo "Chromium cache $$stamp already installed."; \
		exit 0; \
	fi; \
	mkdir -p '$(dir $(CHROMIUM_CACHE_ARCHIVE))' '$(EXT_chromium_WORKDIR)'; \
	if [ -f '$(CHROMIUM_CACHE_ARCHIVE)' ]; then \
		asset='$(CHROMIUM_CACHE_ASSET)'; archive='$(CHROMIUM_CACHE_ARCHIVE)'; \
	elif [ -f '$(CHROMIUM_CACHE_LEGACY_ARCHIVE)' ]; then \
		asset='$(CHROMIUM_CACHE_LEGACY_ASSET)'; archive='$(CHROMIUM_CACHE_LEGACY_ARCHIVE)'; \
	else \
		echo "Downloading Chromium cache $(CHROMIUM_CACHE_ASSET)..."; \
		if curl --fail --location --output '$(CHROMIUM_CACHE_ARCHIVE).tmp' '$(CHROMIUM_CACHE_URL)'; then \
			asset='$(CHROMIUM_CACHE_ASSET)'; archive='$(CHROMIUM_CACHE_ARCHIVE)'; \
		else \
			rm -f '$(CHROMIUM_CACHE_ARCHIVE).tmp'; \
			echo "Downloading Chromium cache $(CHROMIUM_CACHE_LEGACY_ASSET) (unversioned name)..."; \
			curl --fail --location --output '$(CHROMIUM_CACHE_LEGACY_ARCHIVE).tmp' '$(CHROMIUM_CACHE_LEGACY_URL)'; \
			asset='$(CHROMIUM_CACHE_LEGACY_ASSET)'; archive='$(CHROMIUM_CACHE_LEGACY_ARCHIVE)'; \
		fi; \
		mv -f "$$archive.tmp" "$$archive"; \
	fi; \
	echo "Extracting Chromium cache $$asset..."; \
	rm -rf '$(EXT_chromium_STAGEDIR).new' '$(EXT_chromium_WORKDIR)/src/LICENSE'; \
	tar -xzf "$$archive" -C '$(EXT_chromium_WORKDIR)'; \
	printf '%s\n' "$$asset" > '$(CHROMIUM_CACHE_STAMP)'

chromium:
	@set -e; \
	stamp="$$(cat '$(CHROMIUM_CACHE_STAMP)' 2>/dev/null || true)"; \
	if [ -f '$(CHROMIUM_STAGED)' ] && [ -f '$(CHROMIUM_LICENSE)' ] && \
	   { [ "$$stamp" = '$(CHROMIUM_CACHE_ASSET)' ] || \
	     [ "$$stamp" = '$(CHROMIUM_CACHE_LEGACY_ASSET)' ]; }; then \
		exit 0; \
	fi; \
	if [ -z "$${ZEDBSD_CHROMIUM_NO_CACHE:-}" ] && \
	   [ ! -f '$(CHROMIUM_BUILT)' ] && [ ! -f '$(CHROMIUM_GENERATED)' ]; then \
		if $(MAKE) -f '$(CHROMIUM_MAKEFILE)' chromium-cached; then \
			exit 0; \
		fi; \
		rm -f '$(CHROMIUM_CACHE_ARCHIVE).tmp' '$(CHROMIUM_CACHE_LEGACY_ARCHIVE).tmp'; \
		echo "Chromium cache $(CHROMIUM_CACHE_ASSET) unavailable; falling back to full build."; \
	fi; \
	$(MAKE) -f '$(CHROMIUM_MAKEFILE)' '$(CHROMIUM_STAGED)' '$(CHROMIUM_LICENSE)'

build: chromium

$(eval $(call USERLAND_PACKAGE,chromium,Chromium web browser,x86_64 arm64 riscv64,n,package,,y,\
	packages,chromium,desktop/libkeiland desktop/libvulkan desktop/libwayland))

PACKAGE_INPUTS += $(if $(filter chromium,$(USER_PROGRAMS)),\
	$(CHROMIUM_STAGED) $(CHROMIUM_LICENSE) $(abspath $(CHROMIUM_DIR))/chromium.sh)
PACKAGE_FILES += $(if $(filter chromium,$(USER_PROGRAMS)),\
	--file /usr/lib/chromium/chrome=$(CHROMIUM_STAGE_DIR)/chrome \
	--mode /usr/lib/chromium/chrome=0755 \
	$(foreach f,$(CHROMIUM_RUNTIME_FILES),\
		--file /usr/lib/chromium/$(f)=$(CHROMIUM_STAGE_DIR)/$(f) \
		--mode /usr/lib/chromium/$(f)=0644) \
	--subtree /usr/lib/chromium/locales=$(CHROMIUM_STAGE_DIR)/locales \
	--subtree /usr/lib/chromium/resources=$(CHROMIUM_STAGE_DIR)/resources \
	--file $(PACKAGE_BINDIR)/chromium=$(abspath $(CHROMIUM_DIR))/chromium.sh \
	--mode $(PACKAGE_BINDIR)/chromium=0755 \
	--file /usr/share/licenses/chromium/LICENSE=$(CHROMIUM_LICENSE))
