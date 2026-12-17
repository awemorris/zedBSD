# zedBSD optional Cirrus Logic audio firmware package (CS42L43 codec patch, CS35L56 amplifier firmware and tuning)
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
include $(dir $(lastword $(MAKEFILE_LIST)))../../base/package.mk
include $(if $(TOPLEVEL_BUILD),userland/firmware,$(ZEDBSD_REPO_ROOT)/userland/firmware)/zedbsd-firmware.mk

# Every file is one CACHE-NAME|UPSTREAM-PATH|SIZE|SHA-256 entry.  The cache
# names are distinct, so one flat cache directory holds the whole set.
override CIRRUS_AUDIO_FIRMWARE_FIXTURE_GOAL := cirrus-audio-firmware-fixture-cache
ifneq ($(filter $(CIRRUS_AUDIO_FIRMWARE_FIXTURE_GOAL),$(MAKECMDGOALS)),)
ifneq ($(strip $(MAKECMDGOALS)),$(CIRRUS_AUDIO_FIRMWARE_FIXTURE_GOAL))
$(error $(CIRRUS_AUDIO_FIRMWARE_FIXTURE_GOAL) must be the only requested goal)
endif
# Only the hermetic focused fixture may replace acquisition identities.  This
# goal cannot assemble an image, and every later production goal restores the
# immutable values in the other branch.
CIRRUS_AUDIO_FIRMWARE_BASE_URL ?= https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
CIRRUS_AUDIO_FIRMWARE_REVISION ?= c46910a4cbd8332ac45205424c5383dfbcb99ac5
CIRRUS_AUDIO_FIRMWARE_URL_SUFFIX ?=
CIRRUS_AUDIO_FIRMWARE_FILES ?= \
	cs42l43.bin|cs42l43.bin|560|8708742e09d2d392d8e2731f9ba06fdb73486362e4df576c0b32c34b1cf825ce \
	CS35L56_Rev3.11.20.wmfw|cirrus/cs35l56/CS35L56_Rev3.11.20.wmfw|33388|bc08e85c477bd851ee71375460d171c0a8b6cbe48cf84c9ff3386e6cdc9575c7 \
	cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampl.bin|cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampl.bin|12892|0c030ead061030307b5e5c48f80e2030443326b6f6087a6fd992546a30526e5e \
	cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampr.bin|cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampr.bin|12896|a558d734afe1810fa9311a934e8eb44b3774abf4356a0989080f67d15431ffba \
	cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampl.bin|cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampl.bin|12872|5268ca521b92bd9aeead4660dab110b9e80a40156bbaa79ae4f1036763335a6f \
	cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampr.bin|cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampr.bin|12872|138d7174957c98ee95a119592b3fdb706f49a1f04da49582a2e07b3cffdf402c \
	LICENSE.cirrus|LICENSES/LICENSE.cirrus|26746|ff6e5ab98d3e3c50d9e750580059bc23a0663a5613659828d0536db44c38f4e0 \
	WHENCE|WHENCE|542288|783450053f1668b80783e50dc84ddc1dc17379ee80cd3e7f55e8f77d5359cfdc
# The package directory of the zedBSD firmware repository; empty fetches
# from the upstream alone (userland/firmware/zedbsd-firmware.mk).
CIRRUS_AUDIO_FIRMWARE_ZEDBSD_URL ?=
# The fixture does not ask about the license unless it sets this to y.
CIRRUS_AUDIO_FIRMWARE_LICENSE_PROMPT ?= n
CIRRUS_AUDIO_FIRMWARE_FETCH ?= curl --fail --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5
else
# Production callers cannot replace the source, accepted bytes, verifier, or
# installed mapping from the command line while the static manifest continues
# to describe this reviewed package.  The package holds the files the ace
# driver reads for the codec patch and for the two speaker amplifiers of PCI
# subsystem 17aa:233b, with both speaker identifiers, and the license they are
# distributed under.
override CIRRUS_AUDIO_FIRMWARE_BASE_URL := https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
override CIRRUS_AUDIO_FIRMWARE_REVISION := c46910a4cbd8332ac45205424c5383dfbcb99ac5
override CIRRUS_AUDIO_FIRMWARE_URL_SUFFIX := ?id=c46910a4cbd8332ac45205424c5383dfbcb99ac5
override CIRRUS_AUDIO_FIRMWARE_FILES := \
	cs42l43.bin|cs42l43.bin|560|8708742e09d2d392d8e2731f9ba06fdb73486362e4df576c0b32c34b1cf825ce \
	CS35L56_Rev3.11.20.wmfw|cirrus/cs35l56/CS35L56_Rev3.11.20.wmfw|33388|bc08e85c477bd851ee71375460d171c0a8b6cbe48cf84c9ff3386e6cdc9575c7 \
	cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampl.bin|cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampl.bin|12892|0c030ead061030307b5e5c48f80e2030443326b6f6087a6fd992546a30526e5e \
	cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampr.bin|cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampr.bin|12896|a558d734afe1810fa9311a934e8eb44b3774abf4356a0989080f67d15431ffba \
	cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampl.bin|cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampl.bin|12872|5268ca521b92bd9aeead4660dab110b9e80a40156bbaa79ae4f1036763335a6f \
	cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampr.bin|cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampr.bin|12872|138d7174957c98ee95a119592b3fdb706f49a1f04da49582a2e07b3cffdf402c \
	LICENSE.cirrus|LICENSES/LICENSE.cirrus|26746|ff6e5ab98d3e3c50d9e750580059bc23a0663a5613659828d0536db44c38f4e0 \
	WHENCE|WHENCE|542288|783450053f1668b80783e50dc84ddc1dc17379ee80cd3e7f55e8f77d5359cfdc
override CIRRUS_AUDIO_FIRMWARE_ZEDBSD_URL := $(if $(ZEDBSD_FIRMWARE_REPOSITORY_URL),$(ZEDBSD_FIRMWARE_REPOSITORY_URL)/cirrus-audio)
override CIRRUS_AUDIO_FIRMWARE_LICENSE_PROMPT := y
override CIRRUS_AUDIO_FIRMWARE_FETCH := curl --fail --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5
endif

override CIRRUS_AUDIO_FIRMWARE_TAG := 20261124
override CIRRUS_AUDIO_FIRMWARE_TAG_OBJECT := fb38917ad9afbb1df16de8c2d1caa3afbbea312d
override CIRRUS_AUDIO_FIRMWARE_VERSION := 20261124
override CIRRUS_AUDIO_FIRMWARE_SHA256_COMMAND := sha256sum
override CIRRUS_AUDIO_FIRMWARE_FILE_COUNT := $(words $(CIRRUS_AUDIO_FIRMWARE_FILES))

CIRRUS_AUDIO_FIRMWARE_CACHE_ROOT ?= $(if $(TOPLEVEL_BUILD),build,$(ZEDBSD_REPO_ROOT)/build)/sources/firmware/cirrus-audio
override CIRRUS_AUDIO_FIRMWARE_CACHE_DIR := $(CIRRUS_AUDIO_FIRMWARE_CACHE_ROOT)/$(CIRRUS_AUDIO_FIRMWARE_REVISION)
override CIRRUS_AUDIO_FIRMWARE_MANIFEST := userland/firmware/cirrus-audio/cirrus-audio-firmware.manifest

# One cache file of the set: $(call CIRRUS_AUDIO_FIRMWARE_CACHE,CACHE-NAME)
override CIRRUS_AUDIO_FIRMWARE_CACHE = $(CIRRUS_AUDIO_FIRMWARE_CACHE_DIR)/$(1)
override CIRRUS_AUDIO_FIRMWARE_CACHE_FILES := $(foreach entry,$(CIRRUS_AUDIO_FIRMWARE_FILES),$(call CIRRUS_AUDIO_FIRMWARE_CACHE,$(word 1,$(subst |, ,$(entry)))))
# One field of the entry of CACHE-NAME: $(call CIRRUS_AUDIO_FIRMWARE_ENTRY,CACHE-NAME,FIELD)
override CIRRUS_AUDIO_FIRMWARE_ENTRY = $(call ZEDBSD_FIRMWARE_FIELD,$(1),$(2),$(CIRRUS_AUDIO_FIRMWARE_FILES))

override CIRRUS_AUDIO_FIRMWARE_DATA := \
	/lib/firmware/cs42l43.bin=$(call CIRRUS_AUDIO_FIRMWARE_CACHE,cs42l43.bin) \
	/lib/firmware/cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid0.wmfw=$(call CIRRUS_AUDIO_FIRMWARE_CACHE,CS35L56_Rev3.11.20.wmfw) \
	/lib/firmware/cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid1.wmfw=$(call CIRRUS_AUDIO_FIRMWARE_CACHE,CS35L56_Rev3.11.20.wmfw) \
	/lib/firmware/cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampl.bin=$(call CIRRUS_AUDIO_FIRMWARE_CACHE,cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampl.bin) \
	/lib/firmware/cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampr.bin=$(call CIRRUS_AUDIO_FIRMWARE_CACHE,cs35l56-b0-dsp1-misc-17aa233b-spkid0-ampr.bin) \
	/lib/firmware/cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampl.bin=$(call CIRRUS_AUDIO_FIRMWARE_CACHE,cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampl.bin) \
	/lib/firmware/cirrus/cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampr.bin=$(call CIRRUS_AUDIO_FIRMWARE_CACHE,cs35l56-b0-dsp1-misc-17aa233b-spkid1-ampr.bin) \
	/usr/share/licenses/cirrus-audio-firmware/LICENSE.cirrus=$(call CIRRUS_AUDIO_FIRMWARE_CACHE,LICENSE.cirrus) \
	/usr/share/licenses/cirrus-audio-firmware/WHENCE=$(call CIRRUS_AUDIO_FIRMWARE_CACHE,WHENCE) \
	/usr/share/zedbsd/packages/cirrus-audio-firmware.manifest=$(CIRRUS_AUDIO_FIRMWARE_MANIFEST)

# The license the first fetch asks about (userland/firmware/zedbsd-firmware.mk).
# $(call CIRRUS_AUDIO_FIRMWARE_LICENSE_COMMAND,LICENSE-NAME)
override CIRRUS_AUDIO_FIRMWARE_LICENSE_COMMAND = $(call ZEDBSD_FIRMWARE_LICENSE_COMMAND,cirrus-audio-firmware,$(CIRRUS_AUDIO_FIRMWARE_CACHE_ROOT),$(ZEDBSD_FIRMWARE_TREE)/cirrus-audio/cirrus-audio-firmware.notice,$(1),$(call CIRRUS_AUDIO_FIRMWARE_ENTRY,$(1),3),$(call CIRRUS_AUDIO_FIRMWARE_ENTRY,$(1),4),$(CIRRUS_AUDIO_FIRMWARE_ZEDBSD_URL),$(CIRRUS_AUDIO_FIRMWARE_BASE_URL)/$(call CIRRUS_AUDIO_FIRMWARE_ENTRY,$(1),2)$(CIRRUS_AUDIO_FIRMWARE_URL_SUFFIX),$(CIRRUS_AUDIO_FIRMWARE_FETCH))
override CIRRUS_AUDIO_FIRMWARE_LICENSE_COMMANDS = $(call CIRRUS_AUDIO_FIRMWARE_LICENSE_COMMAND,LICENSE.cirrus)
ifneq ($(call ZEDBSD_FIRMWARE_ASK_AT_PARSE,cirrus-audio-firmware,$(filter cirrus-audio-firmware,$(ZEDBSD_USER_PROGRAMS)),$(CIRRUS_AUDIO_FIRMWARE_CACHE_DIR)),)
ifneq ($(shell $(CIRRUS_AUDIO_FIRMWARE_LICENSE_COMMANDS) && echo accepted),accepted)
$(error cirrus-audio-firmware: the firmware license was not accepted; see above)
endif
endif
ifneq ($(filter cirrus-audio-firmware,$(ZEDBSD_USER_PROGRAMS)),)
firmware-licenses: cirrus-audio-firmware-license
firmware-licenses-pending: cirrus-audio-firmware-license-pending
endif
.PHONY: cirrus-audio-firmware-license cirrus-audio-firmware-license-pending
cirrus-audio-firmware-license:
	@if test ! -d '$(CIRRUS_AUDIO_FIRMWARE_CACHE_DIR)'; then $(CIRRUS_AUDIO_FIRMWARE_LICENSE_COMMANDS); fi
cirrus-audio-firmware-license-pending:
	@if test ! -d '$(CIRRUS_AUDIO_FIRMWARE_CACHE_DIR)'; then \
		ZEDBSD_FIRMWARE_LICENSE_MODE=pending $(call CIRRUS_AUDIO_FIRMWARE_LICENSE_COMMAND,LICENSE.cirrus); \
	fi

$(eval $(call USERLAND_PACKAGE,cirrus-audio-firmware,Cirrus Logic audio firmware (CS42L43 CS35L56),x86_64,n,package,,y,firmware,firmware/cirrus-audio,,,data,$(CIRRUS_AUDIO_FIRMWARE_DATA),,))
override USERLAND_cirrus-audio-firmware_DATA := $(CIRRUS_AUDIO_FIRMWARE_DATA)
ZEDBSD_USERLAND_DOWNLOAD_TARGETS += cirrus-audio-firmware

.PHONY: download cirrus-audio-firmware cirrus-audio-firmware-cache cirrus-audio-firmware-fixture-cache

ifndef TOPLEVEL_BUILD
download: cirrus-audio-firmware
endif

cirrus-audio-firmware: $(CIRRUS_AUDIO_FIRMWARE_CACHE_FILES)

cirrus-audio-firmware-fixture-cache: cirrus-audio-firmware-cache

# A selected build revalidates the complete cache.  Existing corruption is an
# error rather than an implicit update.  A missing cache is acquired in a
# sibling directory and published with one rename only after every file
# passes exact type, size, and SHA-256 checks.
cirrus-audio-firmware-cache:
	@set -eu; \
	cache='$(CIRRUS_AUDIO_FIRMWARE_CACHE_DIR)'; \
	files='$(CIRRUS_AUDIO_FIRMWARE_FILES)'; \
	verify_file() { \
		file="$$1"; expected_size="$$2"; expected_hash="$$3"; \
		if test ! -f "$$file" || test -L "$$file"; then \
			echo "cirrus-audio-firmware: missing or unsafe cache file: $$file" >&2; \
			return 1; \
		fi; \
		actual_size=$$(wc -c < "$$file" | tr -d '[:space:]'); \
		if test "$$actual_size" != "$$expected_size"; then \
			echo "cirrus-audio-firmware: size mismatch for $$file: expected $$expected_size, got $$actual_size" >&2; \
			return 1; \
		fi; \
		actual_hash=$$('$(CIRRUS_AUDIO_FIRMWARE_SHA256_COMMAND)' "$$file" | awk '{print $$1}'); \
		if test "$$actual_hash" != "$$expected_hash"; then \
			echo "cirrus-audio-firmware: SHA-256 mismatch for $$file" >&2; \
			return 1; \
		fi; \
	}; \
	verify_cache() { \
		directory="$$1"; \
		entry_count=$$(find "$$directory" -mindepth 1 -maxdepth 1 -print | wc -l | tr -d '[:space:]'); \
		if test "$$entry_count" != '$(CIRRUS_AUDIO_FIRMWARE_FILE_COUNT)'; then \
			echo "cirrus-audio-firmware: cache must contain exactly $(CIRRUS_AUDIO_FIRMWARE_FILE_COUNT) files: $$directory" >&2; \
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
			echo "cirrus-audio-firmware: unsafe cache path: $$cache" >&2; \
			exit 1; \
		fi; \
		verify_cache "$$cache"; \
		exit 0; \
	fi; \
	if test '$(CIRRUS_AUDIO_FIRMWARE_LICENSE_PROMPT)' = y; then \
		$(CIRRUS_AUDIO_FIRMWARE_LICENSE_COMMANDS); \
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
		echo "cirrus-audio-firmware: cache acquisition already in progress: $$cache" >&2; \
		exit 1; \
	fi; \
	locked=1; \
	trap cleanup EXIT HUP INT TERM; \
	temporary=$$(mktemp -d "$$parent/.cirrus-audio.$(CIRRUS_AUDIO_FIRMWARE_REVISION).XXXXXX"); \
	repository='$(CIRRUS_AUDIO_FIRMWARE_ZEDBSD_URL)'; \
	fetch() { \
		if test -n "$$repository" && \
			$(CIRRUS_AUDIO_FIRMWARE_FETCH) --output "$$temporary/$$1" "$$repository/$$1"; then \
			return 0; \
		fi; \
		if test -n "$$repository"; then \
			echo "cirrus-audio-firmware: could not fetch $$1 from the zedBSD firmware repository; fetching it from upstream" >&2; \
		fi; \
		$(CIRRUS_AUDIO_FIRMWARE_FETCH) --output "$$temporary/$$1" "$$2"; \
	}; \
	base='$(CIRRUS_AUDIO_FIRMWARE_BASE_URL)'; \
	suffix='$(CIRRUS_AUDIO_FIRMWARE_URL_SUFFIX)'; \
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

$(CIRRUS_AUDIO_FIRMWARE_CACHE_FILES): cirrus-audio-firmware-cache
	@test -f "$@"
