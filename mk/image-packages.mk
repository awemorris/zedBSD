# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# image-packages: the packages the image is made with (CONFIG_IMAGE_PACKAGES),
# installed from the package repository into the root's tree.
#
# The step runs after the root's tree is made ($(BUILD)/rootfs/.stamp) and
# before the tree is packed into the root's image, so that the tree, and the
# image made from it, hold the packages:
#
#   rootfs-platform -> $(IMAGE_PACKAGES_STAMP) -> $(BUILD)/rootfs/.stamp
#   $(ROOT_IMAGE)   -> $(IMAGE_PACKAGES_STAMP)
#
# What it does, for a list that is not empty:
#
#   1. builds sysinst for the build machine ($(BUILD)/host/sysinst) from its
#      own sources, the program that installs on the running system;
#   2. copies the packages' files and what they need from
#      $(IMAGE_PACKAGES_REPO)/ARCH/ into $(BUILD)/image-packages/cache/ARCH/
#      (mk/tools/image-packages-fetch.py), each file checked against the
#      repository's INDEX; a file already there that matches is not fetched
#      again, and IMAGE_PACKAGES_OFFLINE=yes fetches nothing;
#   3. runs sysinst -r $(BUILD)/rootfs install on the copy, as a repository of
#      files, with the machine and ABI of the target, so the root gets the
#      files and the records of /var/pkg/db as an install on the target does;
#      a record's source, which names the cache, is then set to the repository.
#
# The cache is not in the root.  ARCH is the target machine's name as uname -m
# gives it.  An empty list installs nothing.
#
# The list is also written to the root as /usr/share/zedbsd/image-packages, a
# name a line in the order of CONFIG_IMAGE_PACKAGES (an empty file for an empty
# list), so that sysinst can put back a default package that an upgrade of the
# root file system leaves out.
#

IMAGE_PACKAGES_REPO ?= https://pub-963f6fc4b65f454bbbe43eb2389d3a1b.r2.dev/packages
IMAGE_PACKAGES_OFFLINE ?= no

# The list once each: defaults.mk may be read twice and append again.  The
# sorted one is what is installed; the one in the order given is what the root
# is told.
IMAGE_PACKAGES_LIST = $(sort $(CONFIG_IMAGE_PACKAGES))
image_packages_unique = $(if $(1),$(firstword $(1)) $(call image_packages_unique,$(filter-out $(firstword $(1)),$(1))))
IMAGE_PACKAGES_ORDERED = $(strip $(call image_packages_unique,$(CONFIG_IMAGE_PACKAGES)))
IMAGE_PACKAGES_LISTFILE = $(abspath $(BUILD)/rootfs)/usr/share/zedbsd/image-packages
IMAGE_PACKAGES_DIR := $(BUILD)/image-packages
IMAGE_PACKAGES_STAMP := $(IMAGE_PACKAGES_DIR)/.stamp
IMAGE_PACKAGES_CONFIG := $(IMAGE_PACKAGES_DIR)/.config
IMAGE_PACKAGES_CACHE := $(IMAGE_PACKAGES_DIR)/cache
IMAGE_PACKAGES_CONF := $(IMAGE_PACKAGES_DIR)/pkg.conf
IMAGE_PACKAGES_HOST_SYSINST := $(BUILD)/host/sysinst
IMAGE_PACKAGES_HOST_INCLUDE := $(BUILD)/host/sysinst-include

# The machine the packages are for, and the ABI of the system they go in: the
# major number of the version, as uname gives them on the target.
IMAGE_PACKAGES_ARCH := $(strip $(if $(filter arm64,$(ARCHITECTURE)),aarch64,$(ARCHITECTURE)))
IMAGE_PACKAGES_ABI := zedbsd:$(firstword $(subst ., ,$(VERSION)))

IMAGE_PACKAGES_HOST_SOURCES := \
	$(wildcard userland/base/sysinst/*.c userland/base/sysinst/*.h) \
	$(wildcard userland/base/common/sha256.c userland/base/common/sha256.h) \
	$(wildcard userland/base/common/esp-path.c userland/base/common/esp-path.h) \
	$(wildcard userland/desktop/installer/admin/*.c userland/desktop/installer/admin/*.h) \
	$(wildcard userland/base/libz/*.c userland/base/libz/*.h)

# What decides the root's content apart from the files: the list, the machine
# and the ABI.  The file is rewritten only when it changes, and the root's
# tree is made again then, so that a package taken off the list goes.
.PHONY: FORCE_IMAGE_PACKAGES_CONFIG
$(IMAGE_PACKAGES_CONFIG): FORCE_IMAGE_PACKAGES_CONFIG
	@mkdir -p $(dir $@)
	@printf '%s\n' 'arch=$(IMAGE_PACKAGES_ARCH) abi=$(IMAGE_PACKAGES_ABI) packages=$(IMAGE_PACKAGES_LIST)' > $@.new
	@if cmp -s $@.new $@; then rm -f $@.new; else mv -f $@.new $@; fi

ROOTFS_EXTRA_INPUTS += $(IMAGE_PACKAGES_CONFIG)

ifneq ($(strip $(CONFIG_IMAGE_PACKAGES)),)

# sysinst for the machine the build runs on.  The C library's own headers that
# the sources name as crypto/..., zlib/... and so on are reached by links in a
# directory of their own, since that library's other headers must not shadow the
# host's.
$(IMAGE_PACKAGES_HOST_SYSINST): $(IMAGE_PACKAGES_HOST_SOURCES) mk/image-packages.mk
	@mkdir -p $(dir $@) $(IMAGE_PACKAGES_HOST_INCLUDE)
	@for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do \
		ln -sfn $(abspath include/libc)/$$name $(IMAGE_PACKAGES_HOST_INCLUDE)/$$name; \
	done
	$(HOST_CC) -std=gnu99 -Wall -D_GNU_SOURCE -I. -I$(IMAGE_PACKAGES_HOST_INCLUDE) userland/base/sysinst/*.c -o $@

$(IMAGE_PACKAGES_STAMP): $(BUILD)/rootfs/.stamp $(IMAGE_PACKAGES_CONFIG) \
		$(IMAGE_PACKAGES_HOST_SYSINST) mk/image-packages.mk mk/tools/image-packages-fetch.py
	@mkdir -p $(IMAGE_PACKAGES_CACHE)
	$(PYTHON) -I mk/tools/image-packages-fetch.py \
		--repo $(IMAGE_PACKAGES_REPO) --arch $(IMAGE_PACKAGES_ARCH) \
		--cache $(IMAGE_PACKAGES_CACHE) \
		$(if $(filter yes,$(IMAGE_PACKAGES_OFFLINE)),--offline) \
		$(IMAGE_PACKAGES_LIST)
	@printf 'REPO=file://%s\nARCH=%s\nABI=%s\n' \
		'$(abspath $(IMAGE_PACKAGES_CACHE))' '$(IMAGE_PACKAGES_ARCH)' '$(IMAGE_PACKAGES_ABI)' \
		> $(IMAGE_PACKAGES_CONF)
	$(IMAGE_PACKAGES_HOST_SYSINST) -c $(IMAGE_PACKAGES_CONF) -r $(abspath $(BUILD)/rootfs) \
		install $(IMAGE_PACKAGES_LIST)
	@for source in $(abspath $(BUILD)/rootfs)/var/pkg/db/*/+SOURCE; do \
		sed 's|^repo:file://$(abspath $(IMAGE_PACKAGES_CACHE))$$|repo:$(IMAGE_PACKAGES_REPO)|' "$$source" > "$$source.new" && \
		mv -f "$$source.new" "$$source"; \
	done
	@mkdir -p $(dir $(IMAGE_PACKAGES_LISTFILE))
	@: > $(IMAGE_PACKAGES_LISTFILE)
	@for name in $(IMAGE_PACKAGES_ORDERED); do printf '%s\n' "$$name" >> $(IMAGE_PACKAGES_LISTFILE); done
	@touch $@

else

$(IMAGE_PACKAGES_STAMP): $(BUILD)/rootfs/.stamp
	@mkdir -p $(dir $@) $(dir $(IMAGE_PACKAGES_LISTFILE))
	@: > $(IMAGE_PACKAGES_LISTFILE)
	@touch $@

endif
