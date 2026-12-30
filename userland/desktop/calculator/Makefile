# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# Calculator: Keiland's calculator -- the expression as typed and its answer,
# worked out in decimal to 34 digits, and a keypad for fingers, the mouse and
# the keyboard.

CALCULATOR_SOURCES := \
	userland/desktop/calculator/main.c \
	userland/desktop/calculator/window.c \
	userland/desktop/calculator/menu.c \
	userland/desktop/calculator/view.c \
	userland/desktop/calculator/view-lines.c \
	userland/desktop/calculator/view-text.c \
	userland/desktop/calculator/view-keys.c \
	userland/desktop/calculator/history-view.c \
	userland/desktop/calculator/input.c \
	userland/desktop/calculator/keypad.c \
	userland/desktop/calculator/layout.c \
	userland/desktop/calculator/names.c \
	userland/desktop/calculator/engine.c \
	userland/desktop/calculator/history.c \
	userland/desktop/calculator/paste.c \
	userland/desktop/calculator/format.c \
	userland/desktop/calculator/evaluate.c \
	userland/desktop/calculator/expression.c \
	userland/desktop/calculator/hyperbolic.c \
	userland/desktop/calculator/angle.c \
	userland/desktop/calculator/function.c \
	userland/desktop/calculator/number-root.c \
	userland/desktop/calculator/number.c \
	userland/desktop/panes/panes.c \
	userland/desktop/panes/panes-keep.c

$(eval $(call USERLAND_PACKAGE,calculator,calculator - Calculator,x86_64,n,basic,$(CALCULATOR_SOURCES),y,desktop,desktop/calculator,desktop/libvulkan desktop/libwayland desktop/libkeiland desktop/libtruetype,0755,program,,,usr/bin))
