# zedBSD optional Intel xe graphics firmware package
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
include $(dir $(lastword $(MAKEFILE_LIST)))../../base/package.mk
include $(if $(TOPLEVEL_BUILD),userland/firmware,$(ZEDBSD_REPO_ROOT)/userland/firmware)/zedbsd-firmware.mk

# Every file is one CACHE-NAME|UPSTREAM-PATH|SIZE|SHA-256 entry.  The cache
# names are distinct, so one flat cache directory holds the whole set.
override XE_FIRMWARE_FIXTURE_GOAL := xe-firmware-fixture-cache
ifneq ($(filter $(XE_FIRMWARE_FIXTURE_GOAL),$(MAKECMDGOALS)),)
ifneq ($(strip $(MAKECMDGOALS)),$(XE_FIRMWARE_FIXTURE_GOAL))
$(error $(XE_FIRMWARE_FIXTURE_GOAL) must be the only requested goal)
endif
# Only the hermetic focused fixture may replace acquisition identities.  This
# goal cannot assemble an image, and every later production goal restores the
# immutable values in the other branch.
XE_FIRMWARE_BASE_URL ?= https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
XE_FIRMWARE_REVISION ?= dc85ccedc9c973682fbcf4d628ca61174bcc3120
XE_FIRMWARE_URL_SUFFIX ?=
XE_FIRMWARE_FILES ?= \
	lnl_guc_70.bin|xe/lnl_guc_70.bin|344896|50ffe129708bf53fa05f78869356654bdf8c463ab22c394e35707348fa0c1b7a \
	lnl_huc.bin|xe/lnl_huc.bin|643072|320e765cbe42b0f5f95333794a6a00a4e67246d6ad8393b59b64efdc3506cfe9 \
	lnl_gsc_1.bin|xe/lnl_gsc_1.bin|1163264|b9a28846de2df43e8464cb783f965efe3a20df54da26392576583a4e0f4bbef1 \
	xe2lpd_dmc.bin|i915/xe2lpd_dmc.bin|60448|eb6f1283f714b9a8af3492802d1478e774e7795e09d75b56865ddaca3ae07abc \
	mtl_guc_70.bin|i915/mtl_guc_70.bin|320320|7794f0b6abe5fcd9c6f47035dafe2199f30a6e7d230bd5a53fbf8005a60e5911 \
	mtl_huc_gsc.bin|i915/mtl_huc_gsc.bin|561152|3ea23f39e946122d1446565d1a07c0866bf3e3c8819b43134925371d877ca4cd \
	mtl_gsc_1.bin|i915/mtl_gsc_1.bin|1142784|01e8e2bb0eae90e3b4471703bb04d1bd13adb43373480fb10be6f101b877e0f3 \
	mtl_dmc.bin|i915/mtl_dmc.bin|52712|1b3b826195d50fae6611d29e0eb348e641a3ada3e0436ee0b987124f47a0e0db \
	LICENSE.xe|LICENSE.xe|2041|26b3c946f1f378ff25bb3bb7c365d108a2bc0bf08619e5e08bc0e4f9aaa6ee1e \
	LICENSE.i915|LICENSE.i915|2080|8542aeabf2761935122d693561e16766ce1bcc2b0d003204f9040b7d6d929f2e \
	WHENCE|WHENCE|425450|c282239a5a2d849677e9304e6f361e475e1b6e71e7c771c03f8986f71b309527
# The package directory of the zedBSD firmware repository; empty fetches
# from the upstream alone (userland/firmware/zedbsd-firmware.mk).
XE_FIRMWARE_ZEDBSD_URL ?=
# The fixture does not ask about the licenses unless it sets this to y.
XE_FIRMWARE_LICENSE_PROMPT ?= n
XE_FIRMWARE_FETCH ?= curl --fail --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5
else
# Production callers cannot replace the source, accepted bytes, verifier, or
# installed mapping from the command line while the static manifest continues
# to describe this reviewed package.  The package holds every firmware file
# the xe driver names for Lunar Lake (GuC, HuC, GSC and the display DMC) and
# for Meteor Lake and Arrow Lake (the same four), and both licenses they are
# distributed under.
override XE_FIRMWARE_BASE_URL := https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
override XE_FIRMWARE_REVISION := dc85ccedc9c973682fbcf4d628ca61174bcc3120
override XE_FIRMWARE_URL_SUFFIX := ?id=dc85ccedc9c973682fbcf4d628ca61174bcc3120
override XE_FIRMWARE_FILES := \
	lnl_guc_70.bin|xe/lnl_guc_70.bin|344896|50ffe129708bf53fa05f78869356654bdf8c463ab22c394e35707348fa0c1b7a \
	lnl_huc.bin|xe/lnl_huc.bin|643072|320e765cbe42b0f5f95333794a6a00a4e67246d6ad8393b59b64efdc3506cfe9 \
	lnl_gsc_1.bin|xe/lnl_gsc_1.bin|1163264|b9a28846de2df43e8464cb783f965efe3a20df54da26392576583a4e0f4bbef1 \
	xe2lpd_dmc.bin|i915/xe2lpd_dmc.bin|60448|eb6f1283f714b9a8af3492802d1478e774e7795e09d75b56865ddaca3ae07abc \
	mtl_guc_70.bin|i915/mtl_guc_70.bin|320320|7794f0b6abe5fcd9c6f47035dafe2199f30a6e7d230bd5a53fbf8005a60e5911 \
	mtl_huc_gsc.bin|i915/mtl_huc_gsc.bin|561152|3ea23f39e946122d1446565d1a07c0866bf3e3c8819b43134925371d877ca4cd \
	mtl_gsc_1.bin|i915/mtl_gsc_1.bin|1142784|01e8e2bb0eae90e3b4471703bb04d1bd13adb43373480fb10be6f101b877e0f3 \
	mtl_dmc.bin|i915/mtl_dmc.bin|52712|1b3b826195d50fae6611d29e0eb348e641a3ada3e0436ee0b987124f47a0e0db \
	LICENSE.xe|LICENSE.xe|2041|26b3c946f1f378ff25bb3bb7c365d108a2bc0bf08619e5e08bc0e4f9aaa6ee1e \
	LICENSE.i915|LICENSE.i915|2080|8542aeabf2761935122d693561e16766ce1bcc2b0d003204f9040b7d6d929f2e \
	WHENCE|WHENCE|425450|c282239a5a2d849677e9304e6f361e475e1b6e71e7c771c03f8986f71b309527
override XE_FIRMWARE_ZEDBSD_URL := $(if $(ZEDBSD_FIRMWARE_REPOSITORY_URL),$(ZEDBSD_FIRMWARE_REPOSITORY_URL)/xe)
override XE_FIRMWARE_LICENSE_PROMPT := y
override XE_FIRMWARE_FETCH := curl --fail --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5
endif

override XE_FIRMWARE_TAG := 20260410
override XE_FIRMWARE_TAG_OBJECT := 4585dd5a5f0cee08990d754701d8866d9e9266e6
override XE_FIRMWARE_VERSION := 20260410
override XE_FIRMWARE_SHA256_COMMAND := sha256sum
override XE_FIRMWARE_FILE_COUNT := $(words $(XE_FIRMWARE_FILES))

XE_FIRMWARE_CACHE_ROOT ?= $(if $(TOPLEVEL_BUILD),build,$(ZEDBSD_REPO_ROOT)/build)/sources/firmware/xe
override XE_FIRMWARE_CACHE_DIR := $(XE_FIRMWARE_CACHE_ROOT)/$(XE_FIRMWARE_REVISION)
override XE_FIRMWARE_MANIFEST := userland/firmware/xe/xe-firmware.manifest

# One cache file of the set: $(call XE_FIRMWARE_CACHE,CACHE-NAME)
override XE_FIRMWARE_CACHE = $(XE_FIRMWARE_CACHE_DIR)/$(1)
override XE_FIRMWARE_CACHE_FILES := $(foreach entry,$(XE_FIRMWARE_FILES),$(call XE_FIRMWARE_CACHE,$(word 1,$(subst |, ,$(entry)))))
# One field of the entry of CACHE-NAME: $(call XE_FIRMWARE_ENTRY,CACHE-NAME,FIELD)
override XE_FIRMWARE_ENTRY = $(call ZEDBSD_FIRMWARE_FIELD,$(1),$(2),$(XE_FIRMWARE_FILES))

override XE_FIRMWARE_DATA := \
	/lib/firmware/xe/lnl_guc_70.bin=$(call XE_FIRMWARE_CACHE,lnl_guc_70.bin) \
	/lib/firmware/xe/lnl_huc.bin=$(call XE_FIRMWARE_CACHE,lnl_huc.bin) \
	/lib/firmware/xe/lnl_gsc_1.bin=$(call XE_FIRMWARE_CACHE,lnl_gsc_1.bin) \
	/lib/firmware/i915/xe2lpd_dmc.bin=$(call XE_FIRMWARE_CACHE,xe2lpd_dmc.bin) \
	/lib/firmware/i915/mtl_guc_70.bin=$(call XE_FIRMWARE_CACHE,mtl_guc_70.bin) \
	/lib/firmware/i915/mtl_huc_gsc.bin=$(call XE_FIRMWARE_CACHE,mtl_huc_gsc.bin) \
	/lib/firmware/i915/mtl_gsc_1.bin=$(call XE_FIRMWARE_CACHE,mtl_gsc_1.bin) \
	/lib/firmware/i915/mtl_dmc.bin=$(call XE_FIRMWARE_CACHE,mtl_dmc.bin) \
	/usr/share/licenses/xe-firmware/LICENSE.xe=$(call XE_FIRMWARE_CACHE,LICENSE.xe) \
	/usr/share/licenses/xe-firmware/LICENSE.i915=$(call XE_FIRMWARE_CACHE,LICENSE.i915) \
	/usr/share/licenses/xe-firmware/WHENCE=$(call XE_FIRMWARE_CACHE,WHENCE) \
	/usr/share/zedbsd/packages/xe-firmware.manifest=$(XE_FIRMWARE_MANIFEST)

# The two licenses the first fetch asks about (userland/firmware/zedbsd-firmware.mk);
# both must be accepted.  $(call XE_FIRMWARE_LICENSE_COMMAND,LICENSE-NAME)
override XE_FIRMWARE_LICENSE_COMMAND = $(call ZEDBSD_FIRMWARE_LICENSE_COMMAND,xe-firmware,$(XE_FIRMWARE_CACHE_ROOT),$(ZEDBSD_FIRMWARE_TREE)/xe/xe-firmware.notice,$(1),$(call XE_FIRMWARE_ENTRY,$(1),3),$(call XE_FIRMWARE_ENTRY,$(1),4),$(XE_FIRMWARE_ZEDBSD_URL),$(XE_FIRMWARE_BASE_URL)/$(call XE_FIRMWARE_ENTRY,$(1),2)$(XE_FIRMWARE_URL_SUFFIX),$(XE_FIRMWARE_FETCH))
override XE_FIRMWARE_LICENSE_COMMANDS = $(call XE_FIRMWARE_LICENSE_COMMAND,LICENSE.xe) && $(call XE_FIRMWARE_LICENSE_COMMAND,LICENSE.i915)
ifneq ($(call ZEDBSD_FIRMWARE_ASK_AT_PARSE,xe-firmware,$(filter xe-firmware,$(ZEDBSD_USER_PROGRAMS)),$(XE_FIRMWARE_CACHE_DIR)),)
ifneq ($(shell $(XE_FIRMWARE_LICENSE_COMMANDS) && echo accepted),accepted)
$(error xe-firmware: the firmware licenses were not accepted; see above)
endif
endif
ifneq ($(filter xe-firmware,$(ZEDBSD_USER_PROGRAMS)),)
firmware-licenses: xe-firmware-license
firmware-licenses-pending: xe-firmware-license-pending
endif
.PHONY: xe-firmware-license xe-firmware-license-pending
xe-firmware-license:
	@if test ! -d '$(XE_FIRMWARE_CACHE_DIR)'; then $(XE_FIRMWARE_LICENSE_COMMANDS); fi
xe-firmware-license-pending:
	@if test ! -d '$(XE_FIRMWARE_CACHE_DIR)'; then \
		ZEDBSD_FIRMWARE_LICENSE_MODE=pending $(call XE_FIRMWARE_LICENSE_COMMAND,LICENSE.xe); \
		ZEDBSD_FIRMWARE_LICENSE_MODE=pending $(call XE_FIRMWARE_LICENSE_COMMAND,LICENSE.i915); \
	fi

$(eval $(call USERLAND_PACKAGE,xe-firmware,Intel xe graphics firmware (GuC HuC GSC DMC),x86_64,n,package,,y,firmware,firmware/xe,,,data,$(XE_FIRMWARE_DATA),,))
override USERLAND_xe-firmware_DATA := $(XE_FIRMWARE_DATA)
ZEDBSD_USERLAND_DOWNLOAD_TARGETS += xe-firmware

.PHONY: download xe-firmware xe-firmware-cache xe-firmware-fixture-cache

ifndef TOPLEVEL_BUILD
download: xe-firmware
endif

xe-firmware: $(XE_FIRMWARE_CACHE_FILES)

xe-firmware-fixture-cache: xe-firmware-cache

# A selected build revalidates the complete cache.  Existing corruption is an
# error rather than an implicit update.  A missing cache is acquired in a
# sibling directory and published with one rename only after every file
# passes exact type, size, and SHA-256 checks.
xe-firmware-cache:
	@set -eu; \
	cache='$(XE_FIRMWARE_CACHE_DIR)'; \
	files='$(XE_FIRMWARE_FILES)'; \
	verify_file() { \
		file="$$1"; expected_size="$$2"; expected_hash="$$3"; \
		if test ! -f "$$file" || test -L "$$file"; then \
			echo "xe-firmware: missing or unsafe cache file: $$file" >&2; \
			return 1; \
		fi; \
		actual_size=$$(wc -c < "$$file" | tr -d '[:space:]'); \
		if test "$$actual_size" != "$$expected_size"; then \
			echo "xe-firmware: size mismatch for $$file: expected $$expected_size, got $$actual_size" >&2; \
			return 1; \
		fi; \
		actual_hash=$$('$(XE_FIRMWARE_SHA256_COMMAND)' "$$file" | awk '{print $$1}'); \
		if test "$$actual_hash" != "$$expected_hash"; then \
			echo "xe-firmware: SHA-256 mismatch for $$file" >&2; \
			return 1; \
		fi; \
	}; \
	verify_cache() { \
		directory="$$1"; \
		entry_count=$$(find "$$directory" -mindepth 1 -maxdepth 1 -print | wc -l | tr -d '[:space:]'); \
		if test "$$entry_count" != '$(XE_FIRMWARE_FILE_COUNT)'; then \
			echo "xe-firmware: cache must contain exactly $(XE_FIRMWARE_FILE_COUNT) files: $$directory" >&2; \
			return 1; \
		fi; \
		for entry in $$files; do \
			name=$${entry%%|*}; rest=$${entry#*|}; rest=$${rest#*|}; \
			size=$${rest%%|*}; hash=$${rest#*|}; \
			verify_file "$$directory/$$name" "$$size" "$$hash"; \
		done; \
	}; \
	if test -e "$$cache"; then \
		if test ! -d "$$cache" || test -L "$$cache"; then \
			echo "xe-firmware: unsafe cache path: $$cache" >&2; \
			exit 1; \
		fi; \
		verify_cache "$$cache"; \
		exit 0; \
	fi; \
	if test '$(XE_FIRMWARE_LICENSE_PROMPT)' = y; then \
		$(XE_FIRMWARE_LICENSE_COMMANDS); \
	fi; \
	parent=$${cache%/*}; \
	mkdir -p "$$parent"; \
	lock="$$cache.lock"; \
	locked=0; \
	temporary=; \
	cleanup() { \
		if test -n "$$temporary" && test -d "$$temporary"; then \
			rm -rf -- "$$temporary"; \
		fi; \
		if test "$$locked" = 1 && test -d "$$lock"; then \
			rmdir -- "$$lock"; \
		fi; \
	}; \
	if ! mkdir "$$lock"; then \
		echo "xe-firmware: cache acquisition already in progress: $$cache" >&2; \
		exit 1; \
	fi; \
	locked=1; \
	trap cleanup EXIT HUP INT TERM; \
	temporary=$$(mktemp -d "$$parent/.xe.$(XE_FIRMWARE_REVISION).XXXXXX"); \
	repository='$(XE_FIRMWARE_ZEDBSD_URL)'; \
	fetch() { \
		if test -n "$$repository" && \
			$(XE_FIRMWARE_FETCH) --output "$$temporary/$$1" "$$repository/$$1"; then \
			return 0; \
		fi; \
		if test -n "$$repository"; then \
			echo "xe-firmware: could not fetch $$1 from the zedBSD firmware repository; fetching it from upstream" >&2; \
		fi; \
		$(XE_FIRMWARE_FETCH) --output "$$temporary/$$1" "$$2"; \
	}; \
	base='$(XE_FIRMWARE_BASE_URL)'; \
	suffix='$(XE_FIRMWARE_URL_SUFFIX)'; \
	for entry in $$files; do \
		name=$${entry%%|*}; rest=$${entry#*|}; path=$${rest%%|*}; \
		fetch "$$name" "$$base/$$path$$suffix"; \
	done; \
	verify_cache "$$temporary"; \
	mv -- "$$temporary" "$$cache"; \
	temporary=; \
	rmdir -- "$$lock"; \
	locked=0; \
	trap - EXIT HUP INT TERM

$(XE_FIRMWARE_CACHE_FILES): xe-firmware-cache
	@test -f "$@"
