# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk
include $(REPO_ROOT)/userland/desktop/libonline/sources.mk

# The file manager of the desktop: a Wayland window drawn on the CPU
# and shown with Vulkan; text from libtruetype.  The overlay scroll
# bar is libkeiland's scroll-bar.c, built into the program (it needs
# no canvas).

KEILAND_FILES_SOURCES := \
	userland/desktop/files/main.c \
	userland/desktop/files/window.c \
	userland/desktop/files/dnd.c \
	userland/desktop/files/present.c \
	userland/desktop/files/ui.c \
	userland/desktop/files/ui-panes.c \
	userland/desktop/panes/panes.c \
	userland/desktop/panes/panes-keep.c \
	userland/desktop/files/palette.c \
	userland/desktop/files/ui-tabs.c \
	userland/desktop/files/ui-grid.c \
	userland/desktop/files/dir.c \
	userland/desktop/files/counts.c \
	userland/desktop/files/work.c \
	userland/desktop/files/read.c \
	userland/desktop/files/mime.c \
	userland/desktop/files/places.c \
	userland/desktop/files/cloud.c \
	userland/desktop/files/servers.c \
	userland/desktop/files/devices.c \
	userland/desktop/files/mounts.c \
	userland/desktop/files/ui-input.c \
	userland/desktop/files/suggest.c \
	userland/desktop/files/ui-list.c \
	userland/desktop/files/ui-scrollbar.c \
	userland/desktop/libkeiland/ui/scroll-bar.c \
	userland/desktop/files/ui-field.c \
	userland/desktop/files/rename.c \
	userland/desktop/files/ui-widgets.c \
	userland/desktop/files/select.c \
	userland/desktop/files/task.c \
	userland/desktop/files/task-run.c \
	userland/desktop/files/trash.c \
	userland/desktop/files/undo.c \
	userland/desktop/files/clip.c \
	userland/desktop/files/actions.c \
	userland/desktop/files/extract.c \
	userland/desktop/files/ui-overlay.c \
	userland/desktop/files/search.c \
	userland/desktop/files/ui-search.c \
	userland/desktop/files/ui-home.c \
	userland/desktop/files/thumb.c \
	userland/desktop/files/thumb-cache.c \
	userland/desktop/files/peek.c \
	userland/desktop/files/ui-preview.c \
	userland/desktop/files/apps.c \
	userland/desktop/open-with/open-with.c \
	userland/desktop/files/info.c \
	userland/desktop/files/ui-info.c \
	userland/desktop/files/ui-menu.c \
	userland/desktop/files/ui-help.c \
	userland/desktop/files/menu.c \
	userland/desktop/files/titlebar.c \
	userland/desktop/files/ui-titlebar.c \
	userland/desktop/files/glass.c \
	userland/desktop/files/ui-context.c \
	userland/desktop/files/ui-drag.c \
	userland/desktop/files/ui-desktop.c \
	userland/desktop/files/ui-desktop-actions.c \
	userland/desktop/files/ui-desktop-drag.c \
	userland/desktop/files/desktop-layout.c \
	userland/desktop/files/desktop-folder.c \
	userland/desktop/user-dirs-write.c \
	userland/desktop/files/touch.c \
	userland/desktop/artwork/mark.c \
	userland/desktop/preview/client.c \
	userland/desktop/preview/zedbsd/spawn.c \
	$(LIBONLINE_CORE_SOURCES)

$(eval $(call USERLAND_PACKAGE,files,files - File manager,x86_64,y,basic,$(KEILAND_FILES_SOURCES),y,desktop,desktop/files,desktop/libvulkan desktop/libwayland desktop/libkeiland desktop/libtruetype desktop/preview,0755,program,,,usr/bin))
