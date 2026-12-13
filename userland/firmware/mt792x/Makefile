# zedBSD optional MediaTek MT7920, MT7921, MT7922 and MT7925 Wi-Fi firmware package
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
include $(dir $(lastword $(MAKEFILE_LIST)))../../base/package.mk
include $(if $(TOPLEVEL_BUILD),userland/firmware,$(ZEDBSD_REPO_ROOT)/userland/firmware)/zedbsd-firmware.mk

override MT792X_FIRMWARE_FIXTURE_GOAL := mt792x-firmware-fixture-cache
ifneq ($(filter $(MT792X_FIRMWARE_FIXTURE_GOAL),$(MAKECMDGOALS)),)
ifneq ($(strip $(MAKECMDGOALS)),$(MT792X_FIRMWARE_FIXTURE_GOAL))
$(error $(MT792X_FIRMWARE_FIXTURE_GOAL) must be the only requested goal)
endif
# Only the hermetic focused fixture may replace acquisition identities.  This
# goal cannot assemble an image, and every later production goal restores the
# immutable values in the other branch.
MT792X_FIRMWARE_BASE_URL ?= https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
MT792X_FIRMWARE_REVISION ?= dc85ccedc9c973682fbcf4d628ca61174bcc3120
MT792X_FIRMWARE_URL_SUFFIX ?=
MT792X_FIRMWARE_PATCH_7921_SIZE ?= 92192
MT792X_FIRMWARE_PATCH_7921_SHA256 ?= a276c06c2b772adb50b86639d33c82824ff4c21d617feb78caea74c040b873f6
MT792X_FIRMWARE_RAM_7921_SIZE ?= 792036
MT792X_FIRMWARE_RAM_7921_SHA256 ?= b94217a951518a9c14095765f367bc5dd7698f2dc033941d6f18fc2ebd6a2ab9
MT792X_FIRMWARE_PATCH_7920_SIZE ?= 100384
MT792X_FIRMWARE_PATCH_7920_SHA256 ?= a766c4e39815e554c80ce5b1596095ff283a60db93356679fecd6494f71cee23
MT792X_FIRMWARE_RAM_7920_SIZE ?= 802808
MT792X_FIRMWARE_RAM_7920_SHA256 ?= 3edec74ffe341b917e7fa4ddb2b68851411f2416555f10619a5900fa4b141e6c
MT792X_FIRMWARE_PATCH_7922_SIZE ?= 137632
MT792X_FIRMWARE_PATCH_7922_SHA256 ?= 6d04988f5f44fc41e9404a492291a7a519b38e6aea6369b2f939cd0c70765f5a
MT792X_FIRMWARE_RAM_7922_SIZE ?= 1003092
MT792X_FIRMWARE_RAM_7922_SHA256 ?= 1226f5b30531b2f027897a4a499fb77c31f4a39025c98e5a9896769aaa781fda
MT792X_FIRMWARE_PATCH_7925_SIZE ?= 197792
MT792X_FIRMWARE_PATCH_7925_SHA256 ?= 8b68c73d375cff6dc21a2dd2f29d6f3633e8a2b0875255c9158660fad3abeeb3
MT792X_FIRMWARE_RAM_7925_SIZE ?= 1246968
MT792X_FIRMWARE_RAM_7925_SHA256 ?= f156ca1008bc1f37c110e3028450819f3e6f5226d4c57a36582dc95c5a21451d
MT792X_FIRMWARE_LICENSE_SIZE ?= 561
MT792X_FIRMWARE_LICENSE_SHA256 ?= a90d3f66704d85889945fec5525ea77622549da83aced1aac99828383f8f1805
MT792X_FIRMWARE_WHENCE_SIZE ?= 425450
MT792X_FIRMWARE_WHENCE_SHA256 ?= c282239a5a2d849677e9304e6f361e475e1b6e71e7c771c03f8986f71b309527
# The package directory of the zedBSD firmware repository; empty fetches
# from the upstream alone (userland/firmware/zedbsd-firmware.mk).
MT792X_FIRMWARE_ZEDBSD_URL ?=
# The fixture does not ask about the license unless it sets this to y.
MT792X_FIRMWARE_LICENSE_PROMPT ?= n
MT792X_FIRMWARE_FETCH ?= curl --fail --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5
else
# Production callers cannot replace the source, accepted bytes, verifier, or
# installed mapping from the command line while the static manifest continues
# to describe this reviewed package.
override MT792X_FIRMWARE_BASE_URL := https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
override MT792X_FIRMWARE_REVISION := dc85ccedc9c973682fbcf4d628ca61174bcc3120
override MT792X_FIRMWARE_URL_SUFFIX := ?id=dc85ccedc9c973682fbcf4d628ca61174bcc3120
override MT792X_FIRMWARE_PATCH_7921_SIZE := 92192
override MT792X_FIRMWARE_PATCH_7921_SHA256 := a276c06c2b772adb50b86639d33c82824ff4c21d617feb78caea74c040b873f6
override MT792X_FIRMWARE_RAM_7921_SIZE := 792036
override MT792X_FIRMWARE_RAM_7921_SHA256 := b94217a951518a9c14095765f367bc5dd7698f2dc033941d6f18fc2ebd6a2ab9
override MT792X_FIRMWARE_PATCH_7920_SIZE := 100384
override MT792X_FIRMWARE_PATCH_7920_SHA256 := a766c4e39815e554c80ce5b1596095ff283a60db93356679fecd6494f71cee23
override MT792X_FIRMWARE_RAM_7920_SIZE := 802808
override MT792X_FIRMWARE_RAM_7920_SHA256 := 3edec74ffe341b917e7fa4ddb2b68851411f2416555f10619a5900fa4b141e6c
override MT792X_FIRMWARE_PATCH_7922_SIZE := 137632
override MT792X_FIRMWARE_PATCH_7922_SHA256 := 6d04988f5f44fc41e9404a492291a7a519b38e6aea6369b2f939cd0c70765f5a
override MT792X_FIRMWARE_RAM_7922_SIZE := 1003092
override MT792X_FIRMWARE_RAM_7922_SHA256 := 1226f5b30531b2f027897a4a499fb77c31f4a39025c98e5a9896769aaa781fda
override MT792X_FIRMWARE_PATCH_7925_SIZE := 197792
override MT792X_FIRMWARE_PATCH_7925_SHA256 := 8b68c73d375cff6dc21a2dd2f29d6f3633e8a2b0875255c9158660fad3abeeb3
override MT792X_FIRMWARE_RAM_7925_SIZE := 1246968
override MT792X_FIRMWARE_RAM_7925_SHA256 := f156ca1008bc1f37c110e3028450819f3e6f5226d4c57a36582dc95c5a21451d
override MT792X_FIRMWARE_LICENSE_SIZE := 561
override MT792X_FIRMWARE_LICENSE_SHA256 := a90d3f66704d85889945fec5525ea77622549da83aced1aac99828383f8f1805
override MT792X_FIRMWARE_WHENCE_SIZE := 425450
override MT792X_FIRMWARE_WHENCE_SHA256 := c282239a5a2d849677e9304e6f361e475e1b6e71e7c771c03f8986f71b309527
override MT792X_FIRMWARE_ZEDBSD_URL := $(if $(ZEDBSD_FIRMWARE_REPOSITORY_URL),$(ZEDBSD_FIRMWARE_REPOSITORY_URL)/mt792x)
override MT792X_FIRMWARE_LICENSE_PROMPT := y
override MT792X_FIRMWARE_FETCH := curl --fail --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5
endif

override MT792X_FIRMWARE_TAG := 20260410
override MT792X_FIRMWARE_TAG_OBJECT := 4585dd5a5f0cee08990d754701d8866d9e9266e6
override MT792X_FIRMWARE_PATCH_7921_PATH := mediatek/WIFI_MT7961_patch_mcu_1_2_hdr.bin
override MT792X_FIRMWARE_RAM_7921_PATH := mediatek/WIFI_RAM_CODE_MT7961_1.bin
override MT792X_FIRMWARE_PATCH_7920_PATH := mediatek/WIFI_MT7961_patch_mcu_1a_2_hdr.bin
override MT792X_FIRMWARE_RAM_7920_PATH := mediatek/WIFI_RAM_CODE_MT7961_1a.bin
override MT792X_FIRMWARE_PATCH_7922_PATH := mediatek/WIFI_MT7922_patch_mcu_1_1_hdr.bin
override MT792X_FIRMWARE_RAM_7922_PATH := mediatek/WIFI_RAM_CODE_MT7922_1.bin
override MT792X_FIRMWARE_PATCH_7925_PATH := mediatek/mt7925/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin
override MT792X_FIRMWARE_RAM_7925_PATH := mediatek/mt7925/WIFI_RAM_CODE_MT7925_1_1.bin
override MT792X_FIRMWARE_LICENSE_PATH := LICENCE.mediatek
override MT792X_FIRMWARE_WHENCE_PATH := WHENCE
override MT792X_FIRMWARE_VERSION := 20260410
override MT792X_FIRMWARE_SHA256_COMMAND := sha256sum

MT792X_FIRMWARE_CACHE_ROOT ?= $(if $(TOPLEVEL_BUILD),build,$(ZEDBSD_REPO_ROOT)/build)/sources/firmware/mt792x
override MT792X_FIRMWARE_CACHE_DIR := $(MT792X_FIRMWARE_CACHE_ROOT)/$(MT792X_FIRMWARE_REVISION)
override MT792X_FIRMWARE_CACHE_PATCH_7921 := $(MT792X_FIRMWARE_CACHE_DIR)/WIFI_MT7961_patch_mcu_1_2_hdr.bin
override MT792X_FIRMWARE_CACHE_RAM_7921 := $(MT792X_FIRMWARE_CACHE_DIR)/WIFI_RAM_CODE_MT7961_1.bin
override MT792X_FIRMWARE_CACHE_PATCH_7920 := $(MT792X_FIRMWARE_CACHE_DIR)/WIFI_MT7961_patch_mcu_1a_2_hdr.bin
override MT792X_FIRMWARE_CACHE_RAM_7920 := $(MT792X_FIRMWARE_CACHE_DIR)/WIFI_RAM_CODE_MT7961_1a.bin
override MT792X_FIRMWARE_CACHE_PATCH_7922 := $(MT792X_FIRMWARE_CACHE_DIR)/WIFI_MT7922_patch_mcu_1_1_hdr.bin
override MT792X_FIRMWARE_CACHE_RAM_7922 := $(MT792X_FIRMWARE_CACHE_DIR)/WIFI_RAM_CODE_MT7922_1.bin
override MT792X_FIRMWARE_CACHE_PATCH_7925 := $(MT792X_FIRMWARE_CACHE_DIR)/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin
override MT792X_FIRMWARE_CACHE_RAM_7925 := $(MT792X_FIRMWARE_CACHE_DIR)/WIFI_RAM_CODE_MT7925_1_1.bin
override MT792X_FIRMWARE_CACHE_LICENSE := $(MT792X_FIRMWARE_CACHE_DIR)/LICENCE.mediatek
override MT792X_FIRMWARE_CACHE_WHENCE := $(MT792X_FIRMWARE_CACHE_DIR)/WHENCE
override MT792X_FIRMWARE_MANIFEST := userland/firmware/mt792x/mt792x-firmware.manifest

override MT792X_FIRMWARE_DATA := \
	/lib/firmware/mediatek/WIFI_MT7961_patch_mcu_1_2_hdr.bin=$(MT792X_FIRMWARE_CACHE_PATCH_7921) \
	/lib/firmware/mediatek/WIFI_RAM_CODE_MT7961_1.bin=$(MT792X_FIRMWARE_CACHE_RAM_7921) \
	/lib/firmware/mediatek/WIFI_MT7961_patch_mcu_1a_2_hdr.bin=$(MT792X_FIRMWARE_CACHE_PATCH_7920) \
	/lib/firmware/mediatek/WIFI_RAM_CODE_MT7961_1a.bin=$(MT792X_FIRMWARE_CACHE_RAM_7920) \
	/lib/firmware/mediatek/WIFI_MT7922_patch_mcu_1_1_hdr.bin=$(MT792X_FIRMWARE_CACHE_PATCH_7922) \
	/lib/firmware/mediatek/WIFI_RAM_CODE_MT7922_1.bin=$(MT792X_FIRMWARE_CACHE_RAM_7922) \
	/lib/firmware/mediatek/mt7925/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin=$(MT792X_FIRMWARE_CACHE_PATCH_7925) \
	/lib/firmware/mediatek/mt7925/WIFI_RAM_CODE_MT7925_1_1.bin=$(MT792X_FIRMWARE_CACHE_RAM_7925) \
	/usr/share/licenses/mt792x-firmware/LICENCE.mediatek=$(MT792X_FIRMWARE_CACHE_LICENSE) \
	/usr/share/zedbsd/packages/mt792x-firmware.manifest=$(MT792X_FIRMWARE_MANIFEST)

# The license the first fetch asks about (userland/firmware/zedbsd-firmware.mk).
override MT792X_FIRMWARE_LICENSE_COMMAND = $(call ZEDBSD_FIRMWARE_LICENSE_COMMAND,mt792x-firmware,$(MT792X_FIRMWARE_CACHE_ROOT),$(ZEDBSD_FIRMWARE_TREE)/mt792x/mt792x-firmware.notice,$(MT792X_FIRMWARE_LICENSE_PATH),$(MT792X_FIRMWARE_LICENSE_SIZE),$(MT792X_FIRMWARE_LICENSE_SHA256),$(MT792X_FIRMWARE_ZEDBSD_URL),$(MT792X_FIRMWARE_BASE_URL)/$(MT792X_FIRMWARE_LICENSE_PATH)$(MT792X_FIRMWARE_URL_SUFFIX),$(MT792X_FIRMWARE_FETCH))
ifneq ($(call ZEDBSD_FIRMWARE_ASK_AT_PARSE,mt792x-firmware,$(filter mt792x-firmware,$(ZEDBSD_USER_PROGRAMS)),$(MT792X_FIRMWARE_CACHE_DIR)),)
ifneq ($(shell $(MT792X_FIRMWARE_LICENSE_COMMAND) && echo accepted),accepted)
$(error mt792x-firmware: the firmware license was not accepted; see above)
endif
endif
ifneq ($(filter mt792x-firmware,$(ZEDBSD_USER_PROGRAMS)),)
firmware-licenses: mt792x-firmware-license
firmware-licenses-pending: mt792x-firmware-license-pending
endif
.PHONY: mt792x-firmware-license mt792x-firmware-license-pending
mt792x-firmware-license:
	@if test ! -d '$(MT792X_FIRMWARE_CACHE_DIR)'; then $(MT792X_FIRMWARE_LICENSE_COMMAND); fi
mt792x-firmware-license-pending:
	@if test ! -d '$(MT792X_FIRMWARE_CACHE_DIR)'; then ZEDBSD_FIRMWARE_LICENSE_MODE=pending $(MT792X_FIRMWARE_LICENSE_COMMAND); fi

$(eval $(call USERLAND_PACKAGE,mt792x-firmware,MediaTek MT792x Wi-Fi firmware,x86_64,n,package,,y,firmware,firmware/mt792x,,,data,$(MT792X_FIRMWARE_DATA),,))
override USERLAND_mt792x-firmware_DATA := $(MT792X_FIRMWARE_DATA)
ZEDBSD_USERLAND_DOWNLOAD_TARGETS += mt792x-firmware

.PHONY: download mt792x-firmware mt792x-firmware-cache \
	mt792x-firmware-fixture-cache

ifndef TOPLEVEL_BUILD
download: mt792x-firmware
endif

mt792x-firmware: \
	$(MT792X_FIRMWARE_CACHE_PATCH_7921) \
	$(MT792X_FIRMWARE_CACHE_RAM_7921) \
	$(MT792X_FIRMWARE_CACHE_PATCH_7920) \
	$(MT792X_FIRMWARE_CACHE_RAM_7920) \
	$(MT792X_FIRMWARE_CACHE_PATCH_7922) \
	$(MT792X_FIRMWARE_CACHE_RAM_7922) \
	$(MT792X_FIRMWARE_CACHE_PATCH_7925) \
	$(MT792X_FIRMWARE_CACHE_RAM_7925) \
	$(MT792X_FIRMWARE_CACHE_LICENSE) \
	$(MT792X_FIRMWARE_CACHE_WHENCE)

mt792x-firmware-fixture-cache: mt792x-firmware-cache

# A selected build revalidates the complete cache.  Existing corruption is an
# error rather than an implicit update.  A missing cache is acquired in a
# sibling directory and published with one rename only after all ten files
# pass exact type, size, and SHA-256 checks.
mt792x-firmware-cache:
	@set -eu; \
	cache='$(MT792X_FIRMWARE_CACHE_DIR)'; \
	verify_file() { \
		file="$$1"; expected_size="$$2"; expected_hash="$$3"; \
		if test ! -f "$$file" || test -L "$$file"; then \
			echo "mt792x-firmware: missing or unsafe cache file: $$file" >&2; \
			return 1; \
		fi; \
		actual_size=$$(wc -c < "$$file" | tr -d '[:space:]'); \
		if test "$$actual_size" != "$$expected_size"; then \
			echo "mt792x-firmware: size mismatch for $$file: expected $$expected_size, got $$actual_size" >&2; \
			return 1; \
		fi; \
		actual_hash=$$('$(MT792X_FIRMWARE_SHA256_COMMAND)' "$$file" | awk '{print $$1}'); \
		if test "$$actual_hash" != "$$expected_hash"; then \
			echo "mt792x-firmware: SHA-256 mismatch for $$file" >&2; \
			return 1; \
		fi; \
	}; \
	verify_cache() { \
		directory="$$1"; \
		entry_count=$$(find "$$directory" -mindepth 1 -maxdepth 1 -print | wc -l | tr -d '[:space:]'); \
		if test "$$entry_count" != 10; then \
			echo "mt792x-firmware: cache must contain exactly ten files: $$directory" >&2; \
			return 1; \
		fi; \
		verify_file "$$directory/WIFI_MT7961_patch_mcu_1_2_hdr.bin" '$(MT792X_FIRMWARE_PATCH_7921_SIZE)' '$(MT792X_FIRMWARE_PATCH_7921_SHA256)'; \
		verify_file "$$directory/WIFI_RAM_CODE_MT7961_1.bin" '$(MT792X_FIRMWARE_RAM_7921_SIZE)' '$(MT792X_FIRMWARE_RAM_7921_SHA256)'; \
		verify_file "$$directory/WIFI_MT7961_patch_mcu_1a_2_hdr.bin" '$(MT792X_FIRMWARE_PATCH_7920_SIZE)' '$(MT792X_FIRMWARE_PATCH_7920_SHA256)'; \
		verify_file "$$directory/WIFI_RAM_CODE_MT7961_1a.bin" '$(MT792X_FIRMWARE_RAM_7920_SIZE)' '$(MT792X_FIRMWARE_RAM_7920_SHA256)'; \
		verify_file "$$directory/WIFI_MT7922_patch_mcu_1_1_hdr.bin" '$(MT792X_FIRMWARE_PATCH_7922_SIZE)' '$(MT792X_FIRMWARE_PATCH_7922_SHA256)'; \
		verify_file "$$directory/WIFI_RAM_CODE_MT7922_1.bin" '$(MT792X_FIRMWARE_RAM_7922_SIZE)' '$(MT792X_FIRMWARE_RAM_7922_SHA256)'; \
		verify_file "$$directory/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin" '$(MT792X_FIRMWARE_PATCH_7925_SIZE)' '$(MT792X_FIRMWARE_PATCH_7925_SHA256)'; \
		verify_file "$$directory/WIFI_RAM_CODE_MT7925_1_1.bin" '$(MT792X_FIRMWARE_RAM_7925_SIZE)' '$(MT792X_FIRMWARE_RAM_7925_SHA256)'; \
		verify_file "$$directory/LICENCE.mediatek" '$(MT792X_FIRMWARE_LICENSE_SIZE)' '$(MT792X_FIRMWARE_LICENSE_SHA256)'; \
		verify_file "$$directory/WHENCE" '$(MT792X_FIRMWARE_WHENCE_SIZE)' '$(MT792X_FIRMWARE_WHENCE_SHA256)'; \
	}; \
	if test -e "$$cache"; then \
		if test ! -d "$$cache" || test -L "$$cache"; then \
			echo "mt792x-firmware: unsafe cache path: $$cache" >&2; \
			exit 1; \
		fi; \
		verify_cache "$$cache"; \
		exit 0; \
	fi; \
	if test '$(MT792X_FIRMWARE_LICENSE_PROMPT)' = y; then \
		$(MT792X_FIRMWARE_LICENSE_COMMAND); \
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
		echo "mt792x-firmware: cache acquisition already in progress: $$cache" >&2; \
		exit 1; \
	fi; \
	locked=1; \
	trap cleanup EXIT HUP INT TERM; \
	temporary=$$(mktemp -d "$$parent/.mt792x.$(MT792X_FIRMWARE_REVISION).XXXXXX"); \
	repository='$(MT792X_FIRMWARE_ZEDBSD_URL)'; \
	fetch() { \
		if test -n "$$repository" && \
			$(MT792X_FIRMWARE_FETCH) --output "$$temporary/$$1" "$$repository/$$1"; then \
			return 0; \
		fi; \
		if test -n "$$repository"; then \
			echo "mt792x-firmware: could not fetch $$1 from the zedBSD firmware repository; fetching it from upstream" >&2; \
		fi; \
		$(MT792X_FIRMWARE_FETCH) --output "$$temporary/$$1" "$$2"; \
	}; \
	base='$(MT792X_FIRMWARE_BASE_URL)'; \
	suffix='$(MT792X_FIRMWARE_URL_SUFFIX)'; \
	fetch WIFI_MT7961_patch_mcu_1_2_hdr.bin "$$base/$(MT792X_FIRMWARE_PATCH_7921_PATH)$$suffix"; \
	fetch WIFI_RAM_CODE_MT7961_1.bin "$$base/$(MT792X_FIRMWARE_RAM_7921_PATH)$$suffix"; \
	fetch WIFI_MT7961_patch_mcu_1a_2_hdr.bin "$$base/$(MT792X_FIRMWARE_PATCH_7920_PATH)$$suffix"; \
	fetch WIFI_RAM_CODE_MT7961_1a.bin "$$base/$(MT792X_FIRMWARE_RAM_7920_PATH)$$suffix"; \
	fetch WIFI_MT7922_patch_mcu_1_1_hdr.bin "$$base/$(MT792X_FIRMWARE_PATCH_7922_PATH)$$suffix"; \
	fetch WIFI_RAM_CODE_MT7922_1.bin "$$base/$(MT792X_FIRMWARE_RAM_7922_PATH)$$suffix"; \
	fetch WIFI_MT7925_PATCH_MCU_1_1_hdr.bin "$$base/$(MT792X_FIRMWARE_PATCH_7925_PATH)$$suffix"; \
	fetch WIFI_RAM_CODE_MT7925_1_1.bin "$$base/$(MT792X_FIRMWARE_RAM_7925_PATH)$$suffix"; \
	fetch LICENCE.mediatek "$$base/$(MT792X_FIRMWARE_LICENSE_PATH)$$suffix"; \
	fetch WHENCE "$$base/$(MT792X_FIRMWARE_WHENCE_PATH)$$suffix"; \
	verify_cache "$$temporary"; \
	mv -- "$$temporary" "$$cache"; \
	temporary=; \
	rmdir -- "$$lock"; \
	locked=0; \
	trap - EXIT HUP INT TERM

$(MT792X_FIRMWARE_CACHE_PATCH_7921) \
$(MT792X_FIRMWARE_CACHE_RAM_7921) \
$(MT792X_FIRMWARE_CACHE_PATCH_7920) \
$(MT792X_FIRMWARE_CACHE_RAM_7920) \
$(MT792X_FIRMWARE_CACHE_PATCH_7922) \
$(MT792X_FIRMWARE_CACHE_RAM_7922) \
$(MT792X_FIRMWARE_CACHE_PATCH_7925) \
$(MT792X_FIRMWARE_CACHE_RAM_7925) \
$(MT792X_FIRMWARE_CACHE_LICENSE) \
$(MT792X_FIRMWARE_CACHE_WHENCE): mt792x-firmware-cache
	@test -f "$@"
