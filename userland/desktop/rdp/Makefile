# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../librdp/sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

RDP_SOURCES := \
	userland/desktop/rdp/main.c \
	userland/desktop/rdp/args.c \
	userland/desktop/rdp/session-view.c \
	userland/desktop/rdp/hosts-view.c \
	userland/desktop/rdp/hosts-window.c \
	userland/desktop/rdp/view-text.c \
	userland/desktop/rdp/session-window.c \
	userland/desktop/rdp/rdp-client.c \
	userland/desktop/rdp/rdp-audio.c \
	userland/desktop/rdp/input.c \
	userland/desktop/rdp/store.c \
	userland/desktop/librdp/rdp-tls.c \
	userland/desktop/librdp/rdp-known.c \
	apps/terminal/common/rdp-hosts.c \
	$(LIBRDP_SOURCES)

$(eval $(call USERLAND_PACKAGE,rdp,rdp - Remote Desktop Client,x86_64,n,basic,$(RDP_SOURCES),y,desktop,desktop/rdp,desktop/libmedia desktop/libvulkan desktop/libwayland desktop/libkeiland desktop/libtruetype base/libssl base/libcrypto,0755,program,,,usr/bin))
