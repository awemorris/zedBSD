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
	usage.c \
	report.c \
	sync.c \
	base.c \
	defaults.c \
	pkgcmd.c \
	conf.c \
	db.c \
	meta.c \
	manifest.c \
	archive.c \
	install.c \
	remove.c \
	repo.c \
	update.c \
	query.c \
	util.c \
	version.c \
	prune.c \
	classify.c \
	records.c \
	kernel.c \
	switch.c \
	shared_release.c \
	shared_index.c \
	shared_payload.c \
	shared_pkgcache.c \
	shared_unpack.c \
	shared_common.c

# The files that a base upgrade uses (the lists of moved and removed files, the
# boot service that prunes them, the administrator actions) are installed on
# the platform that has a base release to upgrade to.  Another platform's
# sysinst has only the package commands.
ifeq ($(strip $(PLATFORM)),x86_64)

DATA := \
	/etc/keiland/admin.d/sysinst-list=userland/base/sysinst/sysinst-list.action \
	/etc/keiland/admin.d/sysinst-upgrade=userland/base/sysinst/sysinst-upgrade.action \
	/usr/share/zedbsd/moved-paths=userland/base/sysinst/moved-paths \
	/usr/share/zedbsd/moved-configs=userland/base/sysinst/moved-configs \
	/usr/share/zedbsd/removed-files=userland/base/sysinst/removed-files \
	/usr/share/zedbsd/obsolete-files=userland/base/sysinst/obsolete-files \
	/etc/service.d/prune_moved=userland/base/sysinst/prune_moved.service

endif

include ../package.mk
