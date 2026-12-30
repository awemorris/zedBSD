# The source list of the browser app, read by its Makefile and apps/browser/win32/Makefile.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
KEILAND_BROWSER_DIR := userland/desktop/browser

KEILAND_BROWSER_SOURCES := $(KEILAND_BROWSER_DIR)/main.c \
	$(KEILAND_BROWSER_DIR)/main-posix.c \
	$(KEILAND_BROWSER_DIR)/shell/shell.c \
	$(KEILAND_BROWSER_DIR)/shell/window.c \
	$(KEILAND_BROWSER_DIR)/shell/present.c \
	$(KEILAND_BROWSER_DIR)/shell/present-cpu.c \
	$(KEILAND_BROWSER_DIR)/shell/titlebar.c \
	$(KEILAND_BROWSER_DIR)/shell/menu.c \
	$(KEILAND_BROWSER_DIR)/shell/about.c \
	$(KEILAND_BROWSER_DIR)/shell/keys.c \
	$(KEILAND_BROWSER_DIR)/shell/touch.c \
	$(KEILAND_BROWSER_DIR)/shell/mail.c \
	$(KEILAND_BROWSER_DIR)/shell/security-key.c \
	$(KEILAND_BROWSER_DIR)/shell/clipboard.c \
	$(KEILAND_BROWSER_DIR)/shell/drag.c \
	$(KEILAND_BROWSER_DIR)/shell/files.c \
	$(KEILAND_BROWSER_DIR)/shell/threads.c \
	$(KEILAND_BROWSER_DIR)/shell/audio.c \
	$(KEILAND_BROWSER_DIR)/shell/render.c \
	$(KEILAND_BROWSER_DIR)/shell/video.c \
	$(KEILAND_BROWSER_DIR)/shell/latency.c \
	$(KEILAND_BROWSER_DIR)/shell/stats.c \
	$(KEILAND_BROWSER_DIR)/shell/autopilot.c \
	$(KEILAND_BROWSER_DIR)/shell/prompt.c \
	$(KEILAND_BROWSER_DIR)/shell/notice.c \
	$(KEILAND_BROWSER_DIR)/shell/find.c \
	$(KEILAND_BROWSER_DIR)/shell/tabs.c \
	$(KEILAND_BROWSER_DIR)/shell/location.c \
	$(KEILAND_BROWSER_DIR)/shell/log.c \
	$(KEILAND_BROWSER_DIR)/shell/history.c \
	$(KEILAND_BROWSER_DIR)/shell/library-file.c \
	$(KEILAND_BROWSER_DIR)/shell/history-store.c \
	$(KEILAND_BROWSER_DIR)/shell/bookmark.c \
	$(KEILAND_BROWSER_DIR)/shell/bookmark-store.c \
	$(KEILAND_BROWSER_DIR)/shell/bookmark-add.c \
	$(KEILAND_BROWSER_DIR)/shell/bookmark-html.c \
	$(KEILAND_BROWSER_DIR)/shell/bookmark-bar.c \
	$(KEILAND_BROWSER_DIR)/shell/library.c \
	$(KEILAND_BROWSER_DIR)/shell/library-rows.c \
	$(KEILAND_BROWSER_DIR)/shell/library-view.c \
	$(KEILAND_BROWSER_DIR)/shell/library-sheet.c \
	$(KEILAND_BROWSER_DIR)/shell/library-side.c \
	$(KEILAND_BROWSER_DIR)/shell/library-window.c \
	$(KEILAND_BROWSER_DIR)/shell/unresponsive.c \
	$(KEILAND_BROWSER_DIR)/shell/downloads-rule.c \
	$(KEILAND_BROWSER_DIR)/shell/downloads-card.c \
	$(KEILAND_BROWSER_DIR)/shell/downloads.c \
	userland/desktop/libbrowser/base/os-error.c \
	userland/desktop/panes/panes.c \
	userland/desktop/panes/panes-keep.c \
	userland/desktop/picture/png-write.c
