# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk
include $(REPO_ROOT)/userland/desktop/libonline/sources.mk

KEILAND_SETTINGS_SOURCES := \
	userland/desktop/settings/main.c \
	userland/desktop/settings/window.c \
	userland/desktop/settings/present.c \
	userland/desktop/settings/glass.c \
	userland/desktop/settings/titlebar.c \
	userland/desktop/settings/menu.c \
	userland/desktop/settings/ui.c \
	userland/desktop/settings/widgets.c \
	userland/desktop/settings/glyphs.c \
	userland/desktop/settings/pages.c \
	userland/desktop/settings/machine.c \
	userland/desktop/settings/page-home.c \
	userland/desktop/settings/page-about.c \
	userland/desktop/settings/page-licenses.c \
	userland/desktop/settings/licenses-load.c \
	userland/desktop/settings/licenses.c \
	userland/desktop/settings/welcome.c \
	userland/desktop/settings/media.c \
	userland/desktop/settings/page-users.c \
	userland/desktop/settings/page-users-admin.c \
	userland/desktop/settings/page-users-pin.c \
	userland/desktop/settings/page-users-keys.c \
	userland/desktop/settings/page-users-password.c \
	userland/desktop/settings/dialog.c \
	userland/desktop/settings/page-power.c \
	userland/desktop/settings/page-notifications.c \
	userland/desktop/settings/page-apps.c \
	userland/desktop/open-with/open-with.c \
	userland/desktop/settings/page-network.c \
	userland/desktop/settings/page-wired.c \
	userland/desktop/settings/wired.c \
	userland/desktop/settings/page-storage.c \
	userland/desktop/settings/page-sharing.c \
	userland/desktop/settings/page-cloud.c \
	userland/desktop/settings/cloud.c \
	userland/desktop/settings/cloud-sync.c \
	userland/desktop/settings/cloud-leave.c \
	userland/desktop/settings/cloud-files.c \
	userland/desktop/settings/page-cloud-files.c \
	userland/desktop/settings/cloud-dialog.c \
	userland/desktop/settings/page-remote-desktop.c \
	userland/desktop/settings/page-printers.c \
	userland/desktop/settings/page-bluetooth.c \
	userland/desktop/settings/page-languages.c \
	userland/desktop/settings/page-date-time.c \
	userland/desktop/settings/timezone.c \
	userland/desktop/settings/storage.c \
	userland/desktop/settings/storage-scan.c \
	userland/desktop/settings/storage-trash.c \
	userland/desktop/settings/network.c \
	userland/desktop/settings/network-words.c \
	userland/desktop/settings/search.c \
	userland/desktop/settings/look.c \
	userland/desktop/settings/palette.c \
	userland/desktop/settings/page-look.c \
	userland/desktop/settings/wallpaper-own.c \
	userland/desktop/settings/page-display.c \
	userland/desktop/settings/arrange.c \
	userland/desktop/settings/rotate.c \
	userland/desktop/settings/resolution.c \
	userland/desktop/settings/page-input.c \
	userland/desktop/settings/sound.c \
	userland/desktop/settings/system.c \
	userland/desktop/settings/page-updates.c \
	userland/desktop/settings/updates-check.c \
	userland/desktop/artwork/mark.c \
	userland/desktop/preview/client.c \
	userland/desktop/preview/zedbsd/spawn.c \
	$(LIBONLINE_CORE_SOURCES)

$(eval $(call USERLAND_PACKAGE,settings,settings - Settings,x86_64,y,basic,$(KEILAND_SETTINGS_SOURCES),y,desktop,desktop/settings,desktop/libvulkan desktop/libwayland desktop/libkeiland desktop/libtruetype desktop/preview,0755,program,,,usr/bin))
