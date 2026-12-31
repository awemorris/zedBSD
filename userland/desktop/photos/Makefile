# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

PHOTOS_SOURCES := \
	userland/desktop/photos/main.c \
	userland/desktop/photos/media-worker.c \
	userland/desktop/photos/view.c \
	userland/desktop/photos/pick.c \
	userland/desktop/photos/zoom.c \
	userland/desktop/photos/pan.c \
	userland/desktop/photos/thumbs.c \
	userland/desktop/photos/decode.c \
	userland/desktop/photos/library.c \
	userland/desktop/photos/exif.c \
	userland/desktop/photos/snapshot.c \
	userland/desktop/photos/cache-folders.c \
	userland/desktop/drop-path/drop-path.c \
	userland/desktop/panes/panes.c \
	userland/desktop/panes/panes-keep.c \
	userland/desktop/picture/png-write.c \
	userland/desktop/preview/client.c \
	userland/desktop/preview/zedbsd/spawn.c

$(eval $(call USERLAND_PACKAGE,photos,photos - Photos,x86_64,n,basic,$(PHOTOS_SOURCES),y,desktop,desktop/photos,desktop/libvulkan desktop/libwayland desktop/libkeiland desktop/libtruetype desktop/mediastorage desktop/preview base/libz,0755,program,,,usr/bin))
