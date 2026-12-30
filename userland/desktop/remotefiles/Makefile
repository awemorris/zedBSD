# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# remotefiles: the command of Remote Files, which adds, lists, connects and
# removes the servers that the daemon remotefilesd shows as folders under
# ~/Servers (docs/architecture/remote-files.md).  The user runs it in a
# terminal; the daemon's own files are built by userland/desktop/remotefilesd.

REMOTEFILES_SOURCES := \
	userland/desktop/remotefiles/main.c \
	userland/desktop/remotefiles/command.c \
	userland/desktop/remotefiles/client.c \
	userland/desktop/remotefiles/words.c \
	userland/desktop/remotefiles/servers.c \
	userland/desktop/remotefiles/names.c \
	userland/desktop/remotefiles/target.c \
	userland/desktop/libonline/control.c \
	userland/desktop/libonline/json.c \
	userland/desktop/mediastorage/json.c

$(eval $(call USERLAND_PACKAGE,remotefiles,remotefiles - Servers as folders,*,n,basic,$(REMOTEFILES_SOURCES),y,desktop,desktop/remotefiles,,0755,program,,,usr/bin))
