# zedBSD optional Intel Wi-Fi firmware package (8265, 9260, 9560, AX211)
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
include $(dir $(lastword $(MAKEFILE_LIST)))../../base/package.mk
include $(if $(TOPLEVEL_BUILD),userland/firmware,$(ZEDBSD_REPO_ROOT)/userland/firmware)/zedbsd-firmware.mk

override INTEL_WIFI_FIRMWARE_FIXTURE_GOAL := intel-wifi-firmware-fixture-cache
ifneq ($(filter $(INTEL_WIFI_FIRMWARE_FIXTURE_GOAL),$(MAKECMDGOALS)),)
ifneq ($(strip $(MAKECMDGOALS)),$(INTEL_WIFI_FIRMWARE_FIXTURE_GOAL))
$(error $(INTEL_WIFI_FIRMWARE_FIXTURE_GOAL) must be the only requested goal)
endif
# Only the hermetic focused fixture may replace acquisition identities.  This
# goal cannot assemble an image, and every later production goal restores the
# immutable values in the other branch.
INTEL_WIFI_FIRMWARE_BASE_URL ?= https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
INTEL_WIFI_FIRMWARE_REVISION ?= dc85ccedc9c973682fbcf4d628ca61174bcc3120
INTEL_WIFI_FIRMWARE_URL_SUFFIX ?=
INTEL_WIFI_FIRMWARE_UCODE_SIZE ?= 1736748
INTEL_WIFI_FIRMWARE_UCODE_SHA256 ?= c569c4b0ffe2054a1cedd5affccff2da8515325eeb23f788c7abe9463d1a1514
INTEL_WIFI_FIRMWARE_PNVM_SIZE ?= 55176
INTEL_WIFI_FIRMWARE_PNVM_SHA256 ?= efa9726d4a9d44b83fc9a14cedcf306a4e439e9de919802eb9e92df4ec032b2a
INTEL_WIFI_FIRMWARE_UCODE_8265_SIZE ?= 2432528
INTEL_WIFI_FIRMWARE_UCODE_8265_SHA256 ?= 1336afcd028ed094d1fe33893c84c273bb5711be52970040344a75a12f276d56
INTEL_WIFI_FIRMWARE_UCODE_9260_SIZE ?= 1490508
INTEL_WIFI_FIRMWARE_UCODE_9260_SHA256 ?= 05f4c12514fddfd56fea660b3d2eb6b6e6f4a87a324d5d40464050312ddca911
INTEL_WIFI_FIRMWARE_UCODE_9560_SIZE ?= 1519568
INTEL_WIFI_FIRMWARE_UCODE_9560_SHA256 ?= 9a0c5d938646942f9798e6212579c25771e4bb44301cd409b82abe361ca2c3e0
INTEL_WIFI_FIRMWARE_LICENSE_SIZE ?= 2046
INTEL_WIFI_FIRMWARE_LICENSE_SHA256 ?= 16d5040c7cf851fc693b7542e20870935b99802533ea1bfd231c377a2305e5c5
INTEL_WIFI_FIRMWARE_WHENCE_SIZE ?= 425450
INTEL_WIFI_FIRMWARE_WHENCE_SHA256 ?= c282239a5a2d849677e9304e6f361e475e1b6e71e7c771c03f8986f71b309527
# The package directory of the zedBSD firmware repository; empty fetches
# from the upstream alone (userland/firmware/zedbsd-firmware.mk).
INTEL_WIFI_FIRMWARE_ZEDBSD_URL ?=
# The fixture does not ask about the license unless it sets this to y.
INTEL_WIFI_FIRMWARE_LICENSE_PROMPT ?= n
INTEL_WIFI_FIRMWARE_FETCH ?= curl --fail --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5
else
# Production callers cannot replace the source, accepted bytes, verifier, or
# installed mapping from the command line while the static manifest continues
# to describe this reviewed package.
override INTEL_WIFI_FIRMWARE_BASE_URL := https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
override INTEL_WIFI_FIRMWARE_REVISION := dc85ccedc9c973682fbcf4d628ca61174bcc3120
override INTEL_WIFI_FIRMWARE_URL_SUFFIX := ?id=dc85ccedc9c973682fbcf4d628ca61174bcc3120
override INTEL_WIFI_FIRMWARE_UCODE_SIZE := 1736748
override INTEL_WIFI_FIRMWARE_UCODE_SHA256 := c569c4b0ffe2054a1cedd5affccff2da8515325eeb23f788c7abe9463d1a1514
override INTEL_WIFI_FIRMWARE_PNVM_SIZE := 55176
override INTEL_WIFI_FIRMWARE_PNVM_SHA256 := efa9726d4a9d44b83fc9a14cedcf306a4e439e9de919802eb9e92df4ec032b2a
override INTEL_WIFI_FIRMWARE_UCODE_8265_SIZE := 2432528
override INTEL_WIFI_FIRMWARE_UCODE_8265_SHA256 := 1336afcd028ed094d1fe33893c84c273bb5711be52970040344a75a12f276d56
override INTEL_WIFI_FIRMWARE_UCODE_9260_SIZE := 1490508
override INTEL_WIFI_FIRMWARE_UCODE_9260_SHA256 := 05f4c12514fddfd56fea660b3d2eb6b6e6f4a87a324d5d40464050312ddca911
override INTEL_WIFI_FIRMWARE_UCODE_9560_SIZE := 1519568
override INTEL_WIFI_FIRMWARE_UCODE_9560_SHA256 := 9a0c5d938646942f9798e6212579c25771e4bb44301cd409b82abe361ca2c3e0
override INTEL_WIFI_FIRMWARE_LICENSE_SIZE := 2046
override INTEL_WIFI_FIRMWARE_LICENSE_SHA256 := 16d5040c7cf851fc693b7542e20870935b99802533ea1bfd231c377a2305e5c5
override INTEL_WIFI_FIRMWARE_WHENCE_SIZE := 425450
override INTEL_WIFI_FIRMWARE_WHENCE_SHA256 := c282239a5a2d849677e9304e6f361e475e1b6e71e7c771c03f8986f71b309527
override INTEL_WIFI_FIRMWARE_ZEDBSD_URL := $(if $(ZEDBSD_FIRMWARE_REPOSITORY_URL),$(ZEDBSD_FIRMWARE_REPOSITORY_URL)/intel-wifi)
override INTEL_WIFI_FIRMWARE_LICENSE_PROMPT := y
override INTEL_WIFI_FIRMWARE_FETCH := curl --fail --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5
endif

override INTEL_WIFI_FIRMWARE_TAG := 20260410
override INTEL_WIFI_FIRMWARE_TAG_OBJECT := 4585dd5a5f0cee08990d754701d8866d9e9266e6
override INTEL_WIFI_FIRMWARE_UCODE_PATH := intel/iwlwifi/iwlwifi-so-a0-gf-a0-89.ucode
override INTEL_WIFI_FIRMWARE_PNVM_PATH := intel/iwlwifi/iwlwifi-so-a0-gf-a0.pnvm
override INTEL_WIFI_FIRMWARE_UCODE_8265_PATH := intel/iwlwifi/iwlwifi-8265-36.ucode
override INTEL_WIFI_FIRMWARE_UCODE_9260_PATH := intel/iwlwifi/iwlwifi-9260-th-b0-jf-b0-46.ucode
override INTEL_WIFI_FIRMWARE_UCODE_9560_PATH := intel/iwlwifi/iwlwifi-9000-pu-b0-jf-b0-46.ucode
override INTEL_WIFI_FIRMWARE_LICENSE_PATH := LICENCE.iwlwifi_firmware
override INTEL_WIFI_FIRMWARE_WHENCE_PATH := WHENCE
override INTEL_WIFI_FIRMWARE_VERSION := 89.735b75a4.0
override INTEL_WIFI_FIRMWARE_WHENCE_VERSION := 86.735b75a4.0
override INTEL_WIFI_FIRMWARE_SHA256_COMMAND := sha256sum

INTEL_WIFI_FIRMWARE_CACHE_ROOT ?= $(if $(TOPLEVEL_BUILD),build,$(ZEDBSD_REPO_ROOT)/build)/sources/firmware/intel-wifi
override INTEL_WIFI_FIRMWARE_CACHE_DIR := $(INTEL_WIFI_FIRMWARE_CACHE_ROOT)/$(INTEL_WIFI_FIRMWARE_REVISION)
override INTEL_WIFI_FIRMWARE_CACHE_UCODE := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-so-a0-gf-a0-89.ucode
override INTEL_WIFI_FIRMWARE_CACHE_PNVM := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-so-a0-gf-a0.pnvm
override INTEL_WIFI_FIRMWARE_CACHE_UCODE_8265 := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-8265-36.ucode
override INTEL_WIFI_FIRMWARE_CACHE_UCODE_9260 := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-9260-th-b0-jf-b0-46.ucode
override INTEL_WIFI_FIRMWARE_CACHE_UCODE_9560 := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-9000-pu-b0-jf-b0-46.ucode
override INTEL_WIFI_FIRMWARE_CACHE_LICENSE := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/LICENCE.iwlwifi_firmware
override INTEL_WIFI_FIRMWARE_CACHE_WHENCE := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/WHENCE
override INTEL_WIFI_FIRMWARE_MANIFEST := userland/firmware/intel-wifi/intel-wifi-firmware.manifest

override INTEL_WIFI_FIRMWARE_DATA := \
	/lib/firmware/intel/iwlwifi/iwlwifi-so-a0-gf-a0-89.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_UCODE) \
	/lib/firmware/intel/iwlwifi/iwlwifi-so-a0-gf-a0.pnvm=$(INTEL_WIFI_FIRMWARE_CACHE_PNVM) \
	/lib/firmware/intel/iwlwifi/iwlwifi-8265-36.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_8265) \
	/lib/firmware/intel/iwlwifi/iwlwifi-9260-th-b0-jf-b0-46.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_9260) \
	/lib/firmware/intel/iwlwifi/iwlwifi-9000-pu-b0-jf-b0-46.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_9560) \
	/usr/share/licenses/intel-wifi-firmware/LICENCE.iwlwifi_firmware=$(INTEL_WIFI_FIRMWARE_CACHE_LICENSE) \
	/usr/share/licenses/intel-wifi-firmware/WHENCE=$(INTEL_WIFI_FIRMWARE_CACHE_WHENCE) \
	/usr/share/zedbsd/packages/intel-wifi-firmware.manifest=$(INTEL_WIFI_FIRMWARE_MANIFEST)

# The license the first fetch asks about (userland/firmware/zedbsd-firmware.mk).
override INTEL_WIFI_FIRMWARE_LICENSE_COMMAND = $(call ZEDBSD_FIRMWARE_LICENSE_COMMAND,intel-wifi-firmware,$(INTEL_WIFI_FIRMWARE_CACHE_ROOT),$(ZEDBSD_FIRMWARE_TREE)/intel-wifi/intel-wifi-firmware.notice,$(INTEL_WIFI_FIRMWARE_LICENSE_PATH),$(INTEL_WIFI_FIRMWARE_LICENSE_SIZE),$(INTEL_WIFI_FIRMWARE_LICENSE_SHA256),$(INTEL_WIFI_FIRMWARE_ZEDBSD_URL),$(INTEL_WIFI_FIRMWARE_BASE_URL)/$(INTEL_WIFI_FIRMWARE_LICENSE_PATH)$(INTEL_WIFI_FIRMWARE_URL_SUFFIX),$(INTEL_WIFI_FIRMWARE_FETCH))
ifneq ($(call ZEDBSD_FIRMWARE_ASK_AT_PARSE,intel-wifi-firmware,$(filter intel-wifi-firmware,$(ZEDBSD_USER_PROGRAMS)),$(INTEL_WIFI_FIRMWARE_CACHE_DIR)),)
ifneq ($(shell $(INTEL_WIFI_FIRMWARE_LICENSE_COMMAND) && echo accepted),accepted)
$(error intel-wifi-firmware: the firmware license was not accepted; see above)
endif
endif
ifneq ($(filter intel-wifi-firmware,$(ZEDBSD_USER_PROGRAMS)),)
firmware-licenses: intel-wifi-firmware-license
firmware-licenses-pending: intel-wifi-firmware-license-pending
endif
.PHONY: intel-wifi-firmware-license intel-wifi-firmware-license-pending
intel-wifi-firmware-license:
	@if test ! -d '$(INTEL_WIFI_FIRMWARE_CACHE_DIR)'; then $(INTEL_WIFI_FIRMWARE_LICENSE_COMMAND); fi
intel-wifi-firmware-license-pending:
	@if test ! -d '$(INTEL_WIFI_FIRMWARE_CACHE_DIR)'; then ZEDBSD_FIRMWARE_LICENSE_MODE=pending $(INTEL_WIFI_FIRMWARE_LICENSE_COMMAND); fi

$(eval $(call USERLAND_PACKAGE,intel-wifi-firmware,Intel Wi-Fi firmware,x86_64,n,package,,y,firmware,firmware/intel-wifi,,,data,$(INTEL_WIFI_FIRMWARE_DATA),,))
override USERLAND_intel-wifi-firmware_DATA := $(INTEL_WIFI_FIRMWARE_DATA)
ZEDBSD_USERLAND_DOWNLOAD_TARGETS += intel-wifi-firmware

.PHONY: download intel-wifi-firmware intel-wifi-firmware-cache \
	intel-wifi-firmware-fixture-cache

ifndef TOPLEVEL_BUILD
download: intel-wifi-firmware
endif

intel-wifi-firmware: $(INTEL_WIFI_FIRMWARE_CACHE_UCODE) \
	$(INTEL_WIFI_FIRMWARE_CACHE_PNVM) \
	$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_8265) \
	$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_9260) \
	$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_9560) \
	$(INTEL_WIFI_FIRMWARE_CACHE_LICENSE) \
	$(INTEL_WIFI_FIRMWARE_CACHE_WHENCE)

intel-wifi-firmware-fixture-cache: intel-wifi-firmware-cache

# A selected build revalidates the complete cache.  Existing corruption is an
# error rather than an implicit update.  A missing cache is acquired in a
# sibling directory and published with one rename only after all seven files
# pass exact type, size, and SHA-256 checks.
intel-wifi-firmware-cache:
	@set -eu; \
	cache='$(INTEL_WIFI_FIRMWARE_CACHE_DIR)'; \
	verify_file() { \
		file="$$1"; expected_size="$$2"; expected_hash="$$3"; \
		if test ! -f "$$file" || test -L "$$file"; then \
			echo "intel-wifi-firmware: missing or unsafe cache file: $$file" >&2; \
			return 1; \
		fi; \
		actual_size=$$(wc -c < "$$file" | tr -d '[:space:]'); \
		if test "$$actual_size" != "$$expected_size"; then \
			echo "intel-wifi-firmware: size mismatch for $$file: expected $$expected_size, got $$actual_size" >&2; \
			return 1; \
		fi; \
		actual_hash=$$('$(INTEL_WIFI_FIRMWARE_SHA256_COMMAND)' "$$file" | awk '{print $$1}'); \
		if test "$$actual_hash" != "$$expected_hash"; then \
			echo "intel-wifi-firmware: SHA-256 mismatch for $$file" >&2; \
			return 1; \
		fi; \
	}; \
	verify_cache() { \
		directory="$$1"; \
		entry_count=$$(find "$$directory" -mindepth 1 -maxdepth 1 -print | wc -l | tr -d '[:space:]'); \
		if test "$$entry_count" != 7; then \
			echo "intel-wifi-firmware: cache must contain exactly seven files: $$directory" >&2; \
			return 1; \
		fi; \
		verify_file "$$directory/iwlwifi-so-a0-gf-a0-89.ucode" '$(INTEL_WIFI_FIRMWARE_UCODE_SIZE)' '$(INTEL_WIFI_FIRMWARE_UCODE_SHA256)'; \
		verify_file "$$directory/iwlwifi-so-a0-gf-a0.pnvm" '$(INTEL_WIFI_FIRMWARE_PNVM_SIZE)' '$(INTEL_WIFI_FIRMWARE_PNVM_SHA256)'; \
		verify_file "$$directory/iwlwifi-8265-36.ucode" '$(INTEL_WIFI_FIRMWARE_UCODE_8265_SIZE)' '$(INTEL_WIFI_FIRMWARE_UCODE_8265_SHA256)'; \
		verify_file "$$directory/iwlwifi-9260-th-b0-jf-b0-46.ucode" '$(INTEL_WIFI_FIRMWARE_UCODE_9260_SIZE)' '$(INTEL_WIFI_FIRMWARE_UCODE_9260_SHA256)'; \
		verify_file "$$directory/iwlwifi-9000-pu-b0-jf-b0-46.ucode" '$(INTEL_WIFI_FIRMWARE_UCODE_9560_SIZE)' '$(INTEL_WIFI_FIRMWARE_UCODE_9560_SHA256)'; \
		verify_file "$$directory/LICENCE.iwlwifi_firmware" '$(INTEL_WIFI_FIRMWARE_LICENSE_SIZE)' '$(INTEL_WIFI_FIRMWARE_LICENSE_SHA256)'; \
		verify_file "$$directory/WHENCE" '$(INTEL_WIFI_FIRMWARE_WHENCE_SIZE)' '$(INTEL_WIFI_FIRMWARE_WHENCE_SHA256)'; \
	}; \
	if test -e "$$cache"; then \
		if test ! -d "$$cache" || test -L "$$cache"; then \
			echo "intel-wifi-firmware: unsafe cache path: $$cache" >&2; \
			exit 1; \
		fi; \
		verify_cache "$$cache"; \
		exit 0; \
	fi; \
	if test '$(INTEL_WIFI_FIRMWARE_LICENSE_PROMPT)' = y; then \
		$(INTEL_WIFI_FIRMWARE_LICENSE_COMMAND); \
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
		echo "intel-wifi-firmware: cache acquisition already in progress: $$cache" >&2; \
		exit 1; \
	fi; \
	locked=1; \
	trap cleanup EXIT HUP INT TERM; \
	temporary=$$(mktemp -d "$$parent/.intel-wifi.$(INTEL_WIFI_FIRMWARE_REVISION).XXXXXX"); \
	repository='$(INTEL_WIFI_FIRMWARE_ZEDBSD_URL)'; \
	fetch() { \
		if test -n "$$repository" && \
			$(INTEL_WIFI_FIRMWARE_FETCH) --output "$$temporary/$$1" "$$repository/$$1"; then \
			return 0; \
		fi; \
		if test -n "$$repository"; then \
			echo "intel-wifi-firmware: could not fetch $$1 from the zedBSD firmware repository; fetching it from upstream" >&2; \
		fi; \
		$(INTEL_WIFI_FIRMWARE_FETCH) --output "$$temporary/$$1" "$$2"; \
	}; \
	base='$(INTEL_WIFI_FIRMWARE_BASE_URL)'; \
	suffix='$(INTEL_WIFI_FIRMWARE_URL_SUFFIX)'; \
	fetch iwlwifi-so-a0-gf-a0-89.ucode "$$base/$(INTEL_WIFI_FIRMWARE_UCODE_PATH)$$suffix"; \
	fetch iwlwifi-so-a0-gf-a0.pnvm "$$base/$(INTEL_WIFI_FIRMWARE_PNVM_PATH)$$suffix"; \
	fetch iwlwifi-8265-36.ucode "$$base/$(INTEL_WIFI_FIRMWARE_UCODE_8265_PATH)$$suffix"; \
	fetch iwlwifi-9260-th-b0-jf-b0-46.ucode "$$base/$(INTEL_WIFI_FIRMWARE_UCODE_9260_PATH)$$suffix"; \
	fetch iwlwifi-9000-pu-b0-jf-b0-46.ucode "$$base/$(INTEL_WIFI_FIRMWARE_UCODE_9560_PATH)$$suffix"; \
	fetch LICENCE.iwlwifi_firmware "$$base/$(INTEL_WIFI_FIRMWARE_LICENSE_PATH)$$suffix"; \
	fetch WHENCE "$$base/$(INTEL_WIFI_FIRMWARE_WHENCE_PATH)$$suffix"; \
	verify_cache "$$temporary"; \
	mv -- "$$temporary" "$$cache"; \
	temporary=; \
	rmdir -- "$$lock"; \
	locked=0; \
	trap - EXIT HUP INT TERM

$(INTEL_WIFI_FIRMWARE_CACHE_UCODE) \
$(INTEL_WIFI_FIRMWARE_CACHE_PNVM) \
$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_8265) \
$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_9260) \
$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_9560) \
$(INTEL_WIFI_FIRMWARE_CACHE_LICENSE) \
$(INTEL_WIFI_FIRMWARE_CACHE_WHENCE): intel-wifi-firmware-cache
	@test -f "$@"
