# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# userfs-hw-test, the checks of a userfs mount on a running machine, run with
# userfs-sample (test images only).
USERFS_HW_TEST_SOURCES := tests/userfs-hw-test.c userland/base/userfs-sample/journal.c
$(eval $(call USERLAND_PACKAGE,userfs-hw-test,userfs mount checks,*,n,basic,$(USERFS_HW_TEST_SOURCES),y,tests,tests/userfs-hw-test,,0755,program,,,bin))
