# zedBSD optional Intel Wi-Fi firmware package (8265, 9260, 9560, AX211 and the Ma, So, Bz, Gl, Sc and Sc2 families, with the GF, FM, WH and HR radios)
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
INTEL_WIFI_FIRMWARE_UCODE_MA89_SIZE ?= 1752712
INTEL_WIFI_FIRMWARE_UCODE_MA89_SHA256 ?= 9984b550d78ede691433f6de9d19c16cbf85e1e2806ef42904e790853d2a4227
INTEL_WIFI_FIRMWARE_PNVM_MA_SIZE ?= 55096
INTEL_WIFI_FIRMWARE_PNVM_MA_SHA256 ?= 067f24f8d601e4f0238d53b2a769f5bd58aa2619c780a334d9da83b514dc6199
INTEL_WIFI_FIRMWARE_UCODE_MA_HR89_SIZE ?= 1539788
INTEL_WIFI_FIRMWARE_UCODE_MA_HR89_SHA256 ?= b9bee766ca9ab0d2e7d8cc3e95cb2485b58a0047a82392f67baf51f7328d4291
INTEL_WIFI_FIRMWARE_UCODE_SO_HR89_SIZE ?= 1526956
INTEL_WIFI_FIRMWARE_UCODE_SO_HR89_SHA256 ?= 97a4e5638e579afed5e86072c5b3687f1719c516cf420a7cf7b6eed3b8c5ceee
INTEL_WIFI_FIRMWARE_LICENSE_SIZE ?= 2046
INTEL_WIFI_FIRMWARE_LICENSE_SHA256 ?= 16d5040c7cf851fc693b7542e20870935b99802533ea1bfd231c377a2305e5c5
INTEL_WIFI_FIRMWARE_WHENCE_SIZE ?= 425450
INTEL_WIFI_FIRMWARE_WHENCE_SHA256 ?= c282239a5a2d849677e9304e6f361e475e1b6e71e7c771c03f8986f71b309527
# The second acquisition: the files that need a newer linux-firmware tag.
INTEL_WIFI_FIRMWARE_T2_BASE_URL ?= https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
INTEL_WIFI_FIRMWARE_T2_REVISION ?= c46910a4cbd8332ac45205424c5383dfbcb99ac5
INTEL_WIFI_FIRMWARE_T2_URL_SUFFIX ?=
INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_FM107_SIZE ?= 2164040
INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_FM107_SHA256 ?= 75117e1bc7139e1aae3aff8af24a1118ad3f286e9473b547bedfde29868044d1
INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_WH107_SIZE ?= 2032316
INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_WH107_SHA256 ?= f3492aa5ceab8d5e5ebfcfcce318ce26c7cd77b66c3ed710f35b48f543f1015f
INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_GF100_SIZE ?= 1837560
INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_GF100_SHA256 ?= fac2d6609a1983cbde715bf030f13116ac7d50252c22edc62ffd260bc655ca3e
INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_HR100_SIZE ?= 1584768
INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_HR100_SHA256 ?= 589acc51dd2753be24c0355af8074a72a43dbabcbf2a34d709f7d8aae4ffc2ed
INTEL_WIFI_FIRMWARE_T2_UCODE_GL_FM107_SIZE ?= 2143296
INTEL_WIFI_FIRMWARE_T2_UCODE_GL_FM107_SHA256 ?= cb33a383c65f3bc3bb19db319f50eedcae07c2ea2e53bfb4c88173d0b51144ed
INTEL_WIFI_FIRMWARE_T2_UCODE_SC_FM107_SIZE ?= 2235656
INTEL_WIFI_FIRMWARE_T2_UCODE_SC_FM107_SHA256 ?= 57ba546820b2ebb7f9ab2e6949855b42fddad9ae002bed38192c6651de1013a6
INTEL_WIFI_FIRMWARE_T2_UCODE_SC_WH107_SIZE ?= 2138140
INTEL_WIFI_FIRMWARE_T2_UCODE_SC_WH107_SHA256 ?= c698043b387d08614bbc0c8c7ecd311f92c517e1fd9c14e5afaadff2537b686a
INTEL_WIFI_FIRMWARE_T2_UCODE_SC_GF100_SIZE ?= 1811484
INTEL_WIFI_FIRMWARE_T2_UCODE_SC_GF100_SHA256 ?= 9e660e664024ca4a32d4e3d17c11b764c976c4c722b0f49d2df2833985830d77
INTEL_WIFI_FIRMWARE_T2_UCODE_SC2_WH107_SIZE ?= 2268248
INTEL_WIFI_FIRMWARE_T2_UCODE_SC2_WH107_SHA256 ?= 767dbeee1e53d6b3f6f6ad5e9afc93703bdcd4b52421bc868029d5dbfd3e949d
INTEL_WIFI_FIRMWARE_T2_WHENCE_SIZE ?= 542288
INTEL_WIFI_FIRMWARE_T2_WHENCE_SHA256 ?= 783450053f1668b80783e50dc84ddc1dc17379ee80cd3e7f55e8f77d5359cfdc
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
override INTEL_WIFI_FIRMWARE_UCODE_MA89_SIZE := 1752712
override INTEL_WIFI_FIRMWARE_UCODE_MA89_SHA256 := 9984b550d78ede691433f6de9d19c16cbf85e1e2806ef42904e790853d2a4227
override INTEL_WIFI_FIRMWARE_PNVM_MA_SIZE := 55096
override INTEL_WIFI_FIRMWARE_PNVM_MA_SHA256 := 067f24f8d601e4f0238d53b2a769f5bd58aa2619c780a334d9da83b514dc6199
override INTEL_WIFI_FIRMWARE_UCODE_MA_HR89_SIZE := 1539788
override INTEL_WIFI_FIRMWARE_UCODE_MA_HR89_SHA256 := b9bee766ca9ab0d2e7d8cc3e95cb2485b58a0047a82392f67baf51f7328d4291
override INTEL_WIFI_FIRMWARE_UCODE_SO_HR89_SIZE := 1526956
override INTEL_WIFI_FIRMWARE_UCODE_SO_HR89_SHA256 := 97a4e5638e579afed5e86072c5b3687f1719c516cf420a7cf7b6eed3b8c5ceee
override INTEL_WIFI_FIRMWARE_LICENSE_SIZE := 2046
override INTEL_WIFI_FIRMWARE_LICENSE_SHA256 := 16d5040c7cf851fc693b7542e20870935b99802533ea1bfd231c377a2305e5c5
override INTEL_WIFI_FIRMWARE_WHENCE_SIZE := 425450
override INTEL_WIFI_FIRMWARE_WHENCE_SHA256 := c282239a5a2d849677e9304e6f361e475e1b6e71e7c771c03f8986f71b309527
override INTEL_WIFI_FIRMWARE_T2_BASE_URL := https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
override INTEL_WIFI_FIRMWARE_T2_REVISION := c46910a4cbd8332ac45205424c5383dfbcb99ac5
override INTEL_WIFI_FIRMWARE_T2_URL_SUFFIX := ?id=c46910a4cbd8332ac45205424c5383dfbcb99ac5
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_FM107_SIZE := 2164040
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_FM107_SHA256 := 75117e1bc7139e1aae3aff8af24a1118ad3f286e9473b547bedfde29868044d1
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_WH107_SIZE := 2032316
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_WH107_SHA256 := f3492aa5ceab8d5e5ebfcfcce318ce26c7cd77b66c3ed710f35b48f543f1015f
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_GF100_SIZE := 1837560
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_GF100_SHA256 := fac2d6609a1983cbde715bf030f13116ac7d50252c22edc62ffd260bc655ca3e
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_HR100_SIZE := 1584768
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_HR100_SHA256 := 589acc51dd2753be24c0355af8074a72a43dbabcbf2a34d709f7d8aae4ffc2ed
override INTEL_WIFI_FIRMWARE_T2_UCODE_GL_FM107_SIZE := 2143296
override INTEL_WIFI_FIRMWARE_T2_UCODE_GL_FM107_SHA256 := cb33a383c65f3bc3bb19db319f50eedcae07c2ea2e53bfb4c88173d0b51144ed
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC_FM107_SIZE := 2235656
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC_FM107_SHA256 := 57ba546820b2ebb7f9ab2e6949855b42fddad9ae002bed38192c6651de1013a6
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC_WH107_SIZE := 2138140
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC_WH107_SHA256 := c698043b387d08614bbc0c8c7ecd311f92c517e1fd9c14e5afaadff2537b686a
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC_GF100_SIZE := 1811484
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC_GF100_SHA256 := 9e660e664024ca4a32d4e3d17c11b764c976c4c722b0f49d2df2833985830d77
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC2_WH107_SIZE := 2268248
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC2_WH107_SHA256 := 767dbeee1e53d6b3f6f6ad5e9afc93703bdcd4b52421bc868029d5dbfd3e949d
override INTEL_WIFI_FIRMWARE_T2_WHENCE_SIZE := 542288
override INTEL_WIFI_FIRMWARE_T2_WHENCE_SHA256 := 783450053f1668b80783e50dc84ddc1dc17379ee80cd3e7f55e8f77d5359cfdc
override INTEL_WIFI_FIRMWARE_ZEDBSD_URL := $(if $(ZEDBSD_FIRMWARE_REPOSITORY_URL),$(ZEDBSD_FIRMWARE_REPOSITORY_URL)/intel-wifi)
override INTEL_WIFI_FIRMWARE_LICENSE_PROMPT := y
override INTEL_WIFI_FIRMWARE_FETCH := curl --fail --location --silent --show-error --retry 3 --retry-all-errors --retry-delay 5
endif

override INTEL_WIFI_FIRMWARE_TAG := 20260410
override INTEL_WIFI_FIRMWARE_TAG_OBJECT := 4585dd5a5f0cee08990d754701d8866d9e9266e6
override INTEL_WIFI_FIRMWARE_T2_TAG := 20261124
override INTEL_WIFI_FIRMWARE_T2_TAG_OBJECT := fb38917ad9afbb1df16de8c2d1caa3afbbea312d
override INTEL_WIFI_FIRMWARE_UCODE_PATH := intel/iwlwifi/iwlwifi-so-a0-gf-a0-89.ucode
override INTEL_WIFI_FIRMWARE_PNVM_PATH := intel/iwlwifi/iwlwifi-so-a0-gf-a0.pnvm
override INTEL_WIFI_FIRMWARE_UCODE_8265_PATH := intel/iwlwifi/iwlwifi-8265-36.ucode
override INTEL_WIFI_FIRMWARE_UCODE_9260_PATH := intel/iwlwifi/iwlwifi-9260-th-b0-jf-b0-46.ucode
override INTEL_WIFI_FIRMWARE_UCODE_9560_PATH := intel/iwlwifi/iwlwifi-9000-pu-b0-jf-b0-46.ucode
override INTEL_WIFI_FIRMWARE_UCODE_MA89_PATH := intel/iwlwifi/iwlwifi-ma-b0-gf-a0-89.ucode
override INTEL_WIFI_FIRMWARE_PNVM_MA_PATH := intel/iwlwifi/iwlwifi-ma-b0-gf-a0.pnvm
override INTEL_WIFI_FIRMWARE_UCODE_MA_HR89_PATH := intel/iwlwifi/iwlwifi-ma-b0-hr-b0-89.ucode
override INTEL_WIFI_FIRMWARE_UCODE_SO_HR89_PATH := intel/iwlwifi/iwlwifi-so-a0-hr-b0-89.ucode
override INTEL_WIFI_FIRMWARE_LICENSE_PATH := LICENCE.iwlwifi_firmware
override INTEL_WIFI_FIRMWARE_WHENCE_PATH := WHENCE
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_FM107_PATH := intel/iwlwifi/iwlwifi-bz-b0-fm-c0-c107.ucode
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_WH107_PATH := intel/iwlwifi/iwlwifi-bz-b0-wh-b0-c107.ucode
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_GF100_PATH := intel/iwlwifi/iwlwifi-bz-b0-gf-a0-100.ucode
override INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_HR100_PATH := intel/iwlwifi/iwlwifi-bz-b0-hr-b0-100.ucode
override INTEL_WIFI_FIRMWARE_T2_UCODE_GL_FM107_PATH := intel/iwlwifi/iwlwifi-gl-c0-fm-c0-c107.ucode
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC_FM107_PATH := intel/iwlwifi/iwlwifi-sc-a0-fm-c0-c107.ucode
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC_WH107_PATH := intel/iwlwifi/iwlwifi-sc-a0-wh-b0-c107.ucode
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC_GF100_PATH := intel/iwlwifi/iwlwifi-sc-a0-gf-a0-100.ucode
override INTEL_WIFI_FIRMWARE_T2_UCODE_SC2_WH107_PATH := intel/iwlwifi/iwlwifi-sc2-a0-wh-b0-c107.ucode
override INTEL_WIFI_FIRMWARE_T2_WHENCE_PATH := WHENCE
override INTEL_WIFI_FIRMWARE_VERSION := 89.735b75a4.0
override INTEL_WIFI_FIRMWARE_WHENCE_VERSION := 86.735b75a4.0
override INTEL_WIFI_FIRMWARE_SHA256_COMMAND := sha256sum

INTEL_WIFI_FIRMWARE_CACHE_ROOT ?= $(if $(TOPLEVEL_BUILD),build,$(ZEDBSD_REPO_ROOT)/build)/sources/firmware/intel-wifi
override INTEL_WIFI_FIRMWARE_CACHE_DIR := $(INTEL_WIFI_FIRMWARE_CACHE_ROOT)/$(INTEL_WIFI_FIRMWARE_REVISION)
override INTEL_WIFI_FIRMWARE_T2_CACHE_DIR := $(INTEL_WIFI_FIRMWARE_CACHE_ROOT)/$(INTEL_WIFI_FIRMWARE_T2_REVISION)
override INTEL_WIFI_FIRMWARE_CACHE_UCODE := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-so-a0-gf-a0-89.ucode
override INTEL_WIFI_FIRMWARE_CACHE_PNVM := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-so-a0-gf-a0.pnvm
override INTEL_WIFI_FIRMWARE_CACHE_UCODE_8265 := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-8265-36.ucode
override INTEL_WIFI_FIRMWARE_CACHE_UCODE_9260 := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-9260-th-b0-jf-b0-46.ucode
override INTEL_WIFI_FIRMWARE_CACHE_UCODE_9560 := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-9000-pu-b0-jf-b0-46.ucode
override INTEL_WIFI_FIRMWARE_CACHE_UCODE_MA89 := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-ma-b0-gf-a0-89.ucode
override INTEL_WIFI_FIRMWARE_CACHE_PNVM_MA := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-ma-b0-gf-a0.pnvm
override INTEL_WIFI_FIRMWARE_CACHE_UCODE_MA_HR89 := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-ma-b0-hr-b0-89.ucode
override INTEL_WIFI_FIRMWARE_CACHE_UCODE_SO_HR89 := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/iwlwifi-so-a0-hr-b0-89.ucode
override INTEL_WIFI_FIRMWARE_CACHE_LICENSE := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/LICENCE.iwlwifi_firmware
override INTEL_WIFI_FIRMWARE_CACHE_WHENCE := $(INTEL_WIFI_FIRMWARE_CACHE_DIR)/WHENCE
override INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_FM107 := $(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)/iwlwifi-bz-b0-fm-c0-c107.ucode
override INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_WH107 := $(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)/iwlwifi-bz-b0-wh-b0-c107.ucode
override INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_GF100 := $(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)/iwlwifi-bz-b0-gf-a0-100.ucode
override INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_HR100 := $(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)/iwlwifi-bz-b0-hr-b0-100.ucode
override INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_GL_FM107 := $(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)/iwlwifi-gl-c0-fm-c0-c107.ucode
override INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_FM107 := $(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)/iwlwifi-sc-a0-fm-c0-c107.ucode
override INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_WH107 := $(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)/iwlwifi-sc-a0-wh-b0-c107.ucode
override INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_GF100 := $(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)/iwlwifi-sc-a0-gf-a0-100.ucode
override INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC2_WH107 := $(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)/iwlwifi-sc2-a0-wh-b0-c107.ucode
override INTEL_WIFI_FIRMWARE_CACHE_T2_WHENCE := $(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)/WHENCE
override INTEL_WIFI_FIRMWARE_MANIFEST := userland/firmware/intel-wifi/intel-wifi-firmware.manifest

override INTEL_WIFI_FIRMWARE_DATA := \
	/lib/firmware/intel/iwlwifi/iwlwifi-so-a0-gf-a0-89.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_UCODE) \
	/lib/firmware/intel/iwlwifi/iwlwifi-so-a0-gf-a0.pnvm=$(INTEL_WIFI_FIRMWARE_CACHE_PNVM) \
	/lib/firmware/intel/iwlwifi/iwlwifi-8265-36.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_8265) \
	/lib/firmware/intel/iwlwifi/iwlwifi-9260-th-b0-jf-b0-46.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_9260) \
	/lib/firmware/intel/iwlwifi/iwlwifi-9000-pu-b0-jf-b0-46.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_9560) \
	/lib/firmware/intel/iwlwifi/iwlwifi-ma-b0-gf-a0-89.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_MA89) \
	/lib/firmware/intel/iwlwifi/iwlwifi-ma-b0-gf-a0.pnvm=$(INTEL_WIFI_FIRMWARE_CACHE_PNVM_MA) \
	/lib/firmware/intel/iwlwifi/iwlwifi-ma-b0-hr-b0-89.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_MA_HR89) \
	/lib/firmware/intel/iwlwifi/iwlwifi-so-a0-hr-b0-89.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_SO_HR89) \
	/lib/firmware/intel/iwlwifi/iwlwifi-bz-b0-fm-c0-c107.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_FM107) \
	/lib/firmware/intel/iwlwifi/iwlwifi-bz-b0-wh-b0-c107.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_WH107) \
	/lib/firmware/intel/iwlwifi/iwlwifi-bz-b0-gf-a0-100.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_GF100) \
	/lib/firmware/intel/iwlwifi/iwlwifi-bz-b0-hr-b0-100.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_HR100) \
	/lib/firmware/intel/iwlwifi/iwlwifi-gl-c0-fm-c0-c107.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_GL_FM107) \
	/lib/firmware/intel/iwlwifi/iwlwifi-sc-a0-fm-c0-c107.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_FM107) \
	/lib/firmware/intel/iwlwifi/iwlwifi-sc-a0-wh-b0-c107.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_WH107) \
	/lib/firmware/intel/iwlwifi/iwlwifi-sc-a0-gf-a0-100.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_GF100) \
	/lib/firmware/intel/iwlwifi/iwlwifi-sc2-a0-wh-b0-c107.ucode=$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC2_WH107) \
	/usr/share/licenses/intel-wifi-firmware/WHENCE-20261124=$(INTEL_WIFI_FIRMWARE_CACHE_T2_WHENCE) \
	/usr/share/licenses/intel-wifi-firmware/LICENCE.iwlwifi_firmware=$(INTEL_WIFI_FIRMWARE_CACHE_LICENSE) \
	/usr/share/licenses/intel-wifi-firmware/WHENCE=$(INTEL_WIFI_FIRMWARE_CACHE_WHENCE) \
	/usr/share/zedbsd/packages/intel-wifi-firmware.manifest=$(INTEL_WIFI_FIRMWARE_MANIFEST)

# The license the first fetch asks about (userland/firmware/zedbsd-firmware.mk).
override INTEL_WIFI_FIRMWARE_LICENSE_COMMAND = $(call ZEDBSD_FIRMWARE_LICENSE_COMMAND,intel-wifi-firmware,$(INTEL_WIFI_FIRMWARE_CACHE_ROOT),$(ZEDBSD_FIRMWARE_TREE)/intel-wifi/intel-wifi-firmware.notice,$(INTEL_WIFI_FIRMWARE_LICENSE_PATH),$(INTEL_WIFI_FIRMWARE_LICENSE_SIZE),$(INTEL_WIFI_FIRMWARE_LICENSE_SHA256),$(INTEL_WIFI_FIRMWARE_ZEDBSD_URL),$(INTEL_WIFI_FIRMWARE_BASE_URL)/$(INTEL_WIFI_FIRMWARE_LICENSE_PATH)$(INTEL_WIFI_FIRMWARE_URL_SUFFIX),$(INTEL_WIFI_FIRMWARE_FETCH))
# The question is asked when either cache directory is missing.
ifneq ($(or $(call ZEDBSD_FIRMWARE_ASK_AT_PARSE,intel-wifi-firmware,$(filter intel-wifi-firmware,$(ZEDBSD_USER_PROGRAMS)),$(INTEL_WIFI_FIRMWARE_CACHE_DIR)),$(call ZEDBSD_FIRMWARE_ASK_AT_PARSE,intel-wifi-firmware,$(filter intel-wifi-firmware,$(ZEDBSD_USER_PROGRAMS)),$(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR))),)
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
	@if test ! -d '$(INTEL_WIFI_FIRMWARE_CACHE_DIR)' || test ! -d '$(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)'; then $(INTEL_WIFI_FIRMWARE_LICENSE_COMMAND); fi
intel-wifi-firmware-license-pending:
	@if test ! -d '$(INTEL_WIFI_FIRMWARE_CACHE_DIR)' || test ! -d '$(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)'; then ZEDBSD_FIRMWARE_LICENSE_MODE=pending $(INTEL_WIFI_FIRMWARE_LICENSE_COMMAND); fi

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
	$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_MA89) \
	$(INTEL_WIFI_FIRMWARE_CACHE_PNVM_MA) \
	$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_MA_HR89) \
	$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_SO_HR89) \
	$(INTEL_WIFI_FIRMWARE_CACHE_LICENSE) \
	$(INTEL_WIFI_FIRMWARE_CACHE_WHENCE) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_FM107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_WH107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_GF100) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_HR100) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_GL_FM107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_FM107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_WH107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_GF100) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC2_WH107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_WHENCE)


intel-wifi-firmware-fixture-cache: intel-wifi-firmware-cache

# A selected build revalidates both complete caches.  Existing corruption is an
# error rather than an implicit update.  A missing cache is acquired in a
# sibling directory and published with one rename only after every file
# passes exact type, size, and SHA-256 checks.  The first cache holds the files of
# the first tag, the second the files of the second tag.
intel-wifi-firmware-cache:
	@set -eu; \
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
	verify_count() { \
		entry_count=$$(find "$$1" -mindepth 1 -maxdepth 1 -print | wc -l | tr -d '[:space:]'); \
		if test "$$entry_count" != "$$2"; then \
			echo "intel-wifi-firmware: cache must contain exactly $$2 files: $$1" >&2; \
			return 1; \
		fi; \
	}; \
	verify_t1() { \
		directory="$$1"; \
		verify_count "$$directory" 11; \
		verify_file "$$directory/iwlwifi-so-a0-gf-a0-89.ucode" '$(INTEL_WIFI_FIRMWARE_UCODE_SIZE)' '$(INTEL_WIFI_FIRMWARE_UCODE_SHA256)'; \
		verify_file "$$directory/iwlwifi-so-a0-gf-a0.pnvm" '$(INTEL_WIFI_FIRMWARE_PNVM_SIZE)' '$(INTEL_WIFI_FIRMWARE_PNVM_SHA256)'; \
		verify_file "$$directory/iwlwifi-8265-36.ucode" '$(INTEL_WIFI_FIRMWARE_UCODE_8265_SIZE)' '$(INTEL_WIFI_FIRMWARE_UCODE_8265_SHA256)'; \
		verify_file "$$directory/iwlwifi-9260-th-b0-jf-b0-46.ucode" '$(INTEL_WIFI_FIRMWARE_UCODE_9260_SIZE)' '$(INTEL_WIFI_FIRMWARE_UCODE_9260_SHA256)'; \
		verify_file "$$directory/iwlwifi-9000-pu-b0-jf-b0-46.ucode" '$(INTEL_WIFI_FIRMWARE_UCODE_9560_SIZE)' '$(INTEL_WIFI_FIRMWARE_UCODE_9560_SHA256)'; \
		verify_file "$$directory/iwlwifi-ma-b0-gf-a0-89.ucode" '$(INTEL_WIFI_FIRMWARE_UCODE_MA89_SIZE)' '$(INTEL_WIFI_FIRMWARE_UCODE_MA89_SHA256)'; \
		verify_file "$$directory/iwlwifi-ma-b0-gf-a0.pnvm" '$(INTEL_WIFI_FIRMWARE_PNVM_MA_SIZE)' '$(INTEL_WIFI_FIRMWARE_PNVM_MA_SHA256)'; \
		verify_file "$$directory/iwlwifi-ma-b0-hr-b0-89.ucode" '$(INTEL_WIFI_FIRMWARE_UCODE_MA_HR89_SIZE)' '$(INTEL_WIFI_FIRMWARE_UCODE_MA_HR89_SHA256)'; \
		verify_file "$$directory/iwlwifi-so-a0-hr-b0-89.ucode" '$(INTEL_WIFI_FIRMWARE_UCODE_SO_HR89_SIZE)' '$(INTEL_WIFI_FIRMWARE_UCODE_SO_HR89_SHA256)'; \
		verify_file "$$directory/LICENCE.iwlwifi_firmware" '$(INTEL_WIFI_FIRMWARE_LICENSE_SIZE)' '$(INTEL_WIFI_FIRMWARE_LICENSE_SHA256)'; \
		verify_file "$$directory/WHENCE" '$(INTEL_WIFI_FIRMWARE_WHENCE_SIZE)' '$(INTEL_WIFI_FIRMWARE_WHENCE_SHA256)'; \
	}; \
	verify_t2() { \
		directory="$$1"; \
		verify_count "$$directory" 10; \
		verify_file "$$directory/iwlwifi-bz-b0-fm-c0-c107.ucode" '$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_FM107_SIZE)' '$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_FM107_SHA256)'; \
		verify_file "$$directory/iwlwifi-bz-b0-wh-b0-c107.ucode" '$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_WH107_SIZE)' '$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_WH107_SHA256)'; \
		verify_file "$$directory/iwlwifi-bz-b0-gf-a0-100.ucode" '$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_GF100_SIZE)' '$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_GF100_SHA256)'; \
		verify_file "$$directory/iwlwifi-bz-b0-hr-b0-100.ucode" '$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_HR100_SIZE)' '$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_HR100_SHA256)'; \
		verify_file "$$directory/iwlwifi-gl-c0-fm-c0-c107.ucode" '$(INTEL_WIFI_FIRMWARE_T2_UCODE_GL_FM107_SIZE)' '$(INTEL_WIFI_FIRMWARE_T2_UCODE_GL_FM107_SHA256)'; \
		verify_file "$$directory/iwlwifi-sc-a0-fm-c0-c107.ucode" '$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC_FM107_SIZE)' '$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC_FM107_SHA256)'; \
		verify_file "$$directory/iwlwifi-sc-a0-wh-b0-c107.ucode" '$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC_WH107_SIZE)' '$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC_WH107_SHA256)'; \
		verify_file "$$directory/iwlwifi-sc-a0-gf-a0-100.ucode" '$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC_GF100_SIZE)' '$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC_GF100_SHA256)'; \
		verify_file "$$directory/iwlwifi-sc2-a0-wh-b0-c107.ucode" '$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC2_WH107_SIZE)' '$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC2_WH107_SHA256)'; \
		verify_file "$$directory/WHENCE" '$(INTEL_WIFI_FIRMWARE_T2_WHENCE_SIZE)' '$(INTEL_WIFI_FIRMWARE_T2_WHENCE_SHA256)'; \
	}; \
	fetch() { \
		if test -n "$$repository" && \
			$(INTEL_WIFI_FIRMWARE_FETCH) --output "$$temporary/$$1" "$$repository/$${3:-$$1}"; then \
			return 0; \
		fi; \
		if test -n "$$repository"; then \
			echo "intel-wifi-firmware: could not fetch $${3:-$$1} from the zedBSD firmware repository; fetching it from upstream" >&2; \
		fi; \
		$(INTEL_WIFI_FIRMWARE_FETCH) --output "$$temporary/$$1" "$$2"; \
	}; \
	fetch_t1() { \
		base='$(INTEL_WIFI_FIRMWARE_BASE_URL)'; \
		suffix='$(INTEL_WIFI_FIRMWARE_URL_SUFFIX)'; \
		fetch iwlwifi-so-a0-gf-a0-89.ucode "$$base/$(INTEL_WIFI_FIRMWARE_UCODE_PATH)$$suffix"; \
		fetch iwlwifi-so-a0-gf-a0.pnvm "$$base/$(INTEL_WIFI_FIRMWARE_PNVM_PATH)$$suffix"; \
		fetch iwlwifi-8265-36.ucode "$$base/$(INTEL_WIFI_FIRMWARE_UCODE_8265_PATH)$$suffix"; \
		fetch iwlwifi-9260-th-b0-jf-b0-46.ucode "$$base/$(INTEL_WIFI_FIRMWARE_UCODE_9260_PATH)$$suffix"; \
		fetch iwlwifi-9000-pu-b0-jf-b0-46.ucode "$$base/$(INTEL_WIFI_FIRMWARE_UCODE_9560_PATH)$$suffix"; \
		fetch iwlwifi-ma-b0-gf-a0-89.ucode "$$base/$(INTEL_WIFI_FIRMWARE_UCODE_MA89_PATH)$$suffix"; \
		fetch iwlwifi-ma-b0-gf-a0.pnvm "$$base/$(INTEL_WIFI_FIRMWARE_PNVM_MA_PATH)$$suffix"; \
		fetch iwlwifi-ma-b0-hr-b0-89.ucode "$$base/$(INTEL_WIFI_FIRMWARE_UCODE_MA_HR89_PATH)$$suffix"; \
		fetch iwlwifi-so-a0-hr-b0-89.ucode "$$base/$(INTEL_WIFI_FIRMWARE_UCODE_SO_HR89_PATH)$$suffix"; \
		fetch LICENCE.iwlwifi_firmware "$$base/$(INTEL_WIFI_FIRMWARE_LICENSE_PATH)$$suffix"; \
		fetch WHENCE "$$base/$(INTEL_WIFI_FIRMWARE_WHENCE_PATH)$$suffix"; \
	}; \
	fetch_t2() { \
		base='$(INTEL_WIFI_FIRMWARE_T2_BASE_URL)'; \
		suffix='$(INTEL_WIFI_FIRMWARE_T2_URL_SUFFIX)'; \
		fetch iwlwifi-bz-b0-fm-c0-c107.ucode "$$base/$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_FM107_PATH)$$suffix"; \
		fetch iwlwifi-bz-b0-wh-b0-c107.ucode "$$base/$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_WH107_PATH)$$suffix"; \
		fetch iwlwifi-bz-b0-gf-a0-100.ucode "$$base/$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_GF100_PATH)$$suffix"; \
		fetch iwlwifi-bz-b0-hr-b0-100.ucode "$$base/$(INTEL_WIFI_FIRMWARE_T2_UCODE_BZ_HR100_PATH)$$suffix"; \
		fetch iwlwifi-gl-c0-fm-c0-c107.ucode "$$base/$(INTEL_WIFI_FIRMWARE_T2_UCODE_GL_FM107_PATH)$$suffix"; \
		fetch iwlwifi-sc-a0-fm-c0-c107.ucode "$$base/$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC_FM107_PATH)$$suffix"; \
		fetch iwlwifi-sc-a0-wh-b0-c107.ucode "$$base/$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC_WH107_PATH)$$suffix"; \
		fetch iwlwifi-sc-a0-gf-a0-100.ucode "$$base/$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC_GF100_PATH)$$suffix"; \
		fetch iwlwifi-sc2-a0-wh-b0-c107.ucode "$$base/$(INTEL_WIFI_FIRMWARE_T2_UCODE_SC2_WH107_PATH)$$suffix"; \
		fetch WHENCE "$$base/$(INTEL_WIFI_FIRMWARE_T2_WHENCE_PATH)$$suffix" WHENCE-20261124; \
	}; \
	acquire() { \
		cache="$$1"; verify="$$2"; fetch_all="$$3"; revision="$$4"; \
		if test -e "$$cache"; then \
			if test ! -d "$$cache" || test -L "$$cache"; then \
				echo "intel-wifi-firmware: unsafe cache path: $$cache" >&2; \
				return 1; \
			fi; \
			"$$verify" "$$cache"; \
			return 0; \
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
			return 1; \
		fi; \
		locked=1; \
		trap cleanup EXIT HUP INT TERM; \
		temporary=$$(mktemp -d "$$parent/.intel-wifi.$$revision.XXXXXX"); \
		repository='$(INTEL_WIFI_FIRMWARE_ZEDBSD_URL)'; \
		"$$fetch_all"; \
		"$$verify" "$$temporary"; \
		mv -- "$$temporary" "$$cache"; \
		temporary=; \
		rmdir -- "$$lock"; \
		locked=0; \
		trap - EXIT HUP INT TERM; \
	}; \
	acquire '$(INTEL_WIFI_FIRMWARE_CACHE_DIR)' verify_t1 fetch_t1 '$(INTEL_WIFI_FIRMWARE_REVISION)'; \
	acquire '$(INTEL_WIFI_FIRMWARE_T2_CACHE_DIR)' verify_t2 fetch_t2 '$(INTEL_WIFI_FIRMWARE_T2_REVISION)'

$(INTEL_WIFI_FIRMWARE_CACHE_UCODE) \
$(INTEL_WIFI_FIRMWARE_CACHE_PNVM) \
$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_8265) \
$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_9260) \
$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_9560) \
	$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_MA89) \
	$(INTEL_WIFI_FIRMWARE_CACHE_PNVM_MA) \
	$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_MA_HR89) \
	$(INTEL_WIFI_FIRMWARE_CACHE_UCODE_SO_HR89) \
$(INTEL_WIFI_FIRMWARE_CACHE_LICENSE) \
$(INTEL_WIFI_FIRMWARE_CACHE_WHENCE) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_FM107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_WH107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_GF100) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_BZ_HR100) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_GL_FM107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_FM107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_WH107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC_GF100) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_UCODE_SC2_WH107) \
	$(INTEL_WIFI_FIRMWARE_CACHE_T2_WHENCE): intel-wifi-firmware-cache
	@test -f "$@"
