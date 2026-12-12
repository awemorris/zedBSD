# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

PROG := sysinst
CLASS := basic
MODE := 0755
INSTALL_DIR := sbin
SRCS := \
	main.c \
	version.c \
	prune.c \
	classify.c \
	records.c \
	kernel.c \
	switch.c \
	shared_release.c \
	shared_index.c \
	shared_payload.c \
	shared_unpack.c \
	shared_common.c

DATA := \
	/etc/keiland/admin.d/sysinst-list=userland/base/sysinst/sysinst-list.action \
	/etc/keiland/admin.d/sysinst-upgrade=userland/base/sysinst/sysinst-upgrade.action \
	/usr/share/zedbsd/moved-paths=userland/base/sysinst/moved-paths \
	/usr/share/zedbsd/moved-configs=userland/base/sysinst/moved-configs \
	/usr/share/zedbsd/removed-files=userland/base/sysinst/removed-files \
	/etc/service.d/prune_moved=userland/base/sysinst/prune_moved.service

include ../package.mk
