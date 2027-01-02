# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk
include $(REPO_ROOT)/userland/desktop/libonline/sources.mk

# cloudsync: the daemon that shows the files of online accounts as folders of
# the home and keeps them and the service alike.  The compositor starts it when
# an account is used for storage (docs/architecture/cloud-storage.md).

CLOUDSYNC_SOURCES := \
	userland/desktop/cloudsync/main.c \
	userland/desktop/cloudsync/run.c \
	userland/desktop/cloudsync/stream.c \
	userland/desktop/cloudsync/stream-serve.c \
	userland/desktop/cloudsync/control.c \
	userland/desktop/cloudsync/local.c \
	userland/desktop/cloudsync/leave.c \
	userland/desktop/cloudsync/services.c \
	userland/desktop/cloudsync/account.c \
	userland/desktop/cloudsync/arena.c \
	userland/desktop/cloudsync/engine.c \
	userland/desktop/cloudsync/store.c \
	userland/desktop/cloudsync/tree.c \
	userland/desktop/cloudsync/order.c \
	userland/desktop/cloudsync/item.c \
	userland/desktop/cloudsync/ranges.c \
	userland/desktop/cloudsync/hash.c \
	userland/desktop/cloudsync/names.c \
	userland/desktop/cloudsync/digest.c \
	userland/desktop/cloudsync/fetch.c \
	userland/desktop/cloudsync/mount-read.c \
	userland/desktop/cloudsync/mount-write.c \
	userland/desktop/cloudsync/numbers.c \
	userland/desktop/cloudsync/onedrive.c \
	userland/desktop/cloudsync/onedrive-write.c \
	userland/desktop/cloudsync/gdrive.c \
	userland/desktop/cloudsync/upload.c \
	userland/base/libuserfs/session.c \
	userland/base/libuserfs/answer.c \
	userland/base/libuserfs/list.c \
	$(LIBONLINE_CORE_SOURCES) \
	$(LIBONLINE_NET_SOURCES)

$(eval $(call USERLAND_PACKAGE,cloudsync,cloudsync - Cloud storage daemon,*,n,basic,$(CLOUDSYNC_SOURCES),y,desktop,desktop/cloudsync,desktop/libwayland desktop/libkeiland base/libssl base/libcrypto,0755,program,,,usr/libexec))
