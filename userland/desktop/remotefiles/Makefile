# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# remotefiles: Remote Files' window and command, which add, list, connect and
# remove the servers that the daemon remotefilesd shows as folders under
# ~/Servers (docs/architecture/remote-files.md).  Without arguments it opens
# the window; with them it is the command of a terminal.  The daemon's own
# files are built by userland/desktop/remotefilesd.

REMOTEFILES_SOURCES := \
	userland/desktop/remotefiles/main.c \
	userland/desktop/remotefiles/command.c \
	userland/desktop/remotefiles/window.c \
	userland/desktop/remotefiles/view.c \
	userland/desktop/remotefiles/view-list.c \
	userland/desktop/remotefiles/view-detail.c \
	userland/desktop/remotefiles/view-text.c \
	userland/desktop/remotefiles/form.c \
	userland/desktop/remotefiles/act.c \
	userland/desktop/remotefiles/apply.c \
	userland/desktop/remotefiles/ask.c \
	userland/desktop/remotefiles/client.c \
	userland/desktop/remotefiles/words.c \
	userland/desktop/remotefiles/servers.c \
	userland/desktop/remotefiles/names.c \
	userland/desktop/remotefiles/target.c \
	userland/desktop/libonline/control.c \
	userland/desktop/libonline/json.c \
	userland/desktop/mediastorage/json.c \
	userland/desktop/panes/panes.c \
	userland/desktop/panes/panes-keep.c

$(eval $(call USERLAND_PACKAGE,remotefiles,remotefiles - Servers as folders,*,n,basic,$(REMOTEFILES_SOURCES),y,desktop,desktop/remotefiles,desktop/libvulkan desktop/libwayland desktop/libkeiland desktop/libtruetype,0755,program,,,usr/bin))
