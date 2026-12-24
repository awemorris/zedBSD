# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

#
# The terminal, and the parts of zedBSD's SSH library its settings' tab
# makes keys with (ssh-ed25519 keys and their files) and checks an
# ssh_config with, on libcrypto.
#

KEILAND_TERMINAL_SOURCES := \
	userland/desktop/terminal/main.c \
	userland/desktop/terminal/run.c \
	userland/desktop/terminal/connection-process.c \
	userland/desktop/terminal/screen.c \
	userland/desktop/terminal/keys.c \
	userland/desktop/terminal/font.c \
	userland/desktop/terminal/render-build.c \
	userland/desktop/terminal/render.c \
	userland/desktop/terminal/display-vulkan.c \
	userland/desktop/terminal/window.c \
	userland/desktop/terminal/frame-wayland.c \
	userland/desktop/terminal/menu.c \
	userland/desktop/terminal/clipboard.c \
	userland/desktop/terminal/tabs.c \
	userland/desktop/terminal/primary.c \
	userland/desktop/terminal/touch.c \
	userland/desktop/terminal/width.c \
	userland/desktop/terminal/marks.c \
	userland/desktop/terminal/settings.c \
	userland/desktop/terminal/settings-page.c \
	userland/desktop/terminal/settings-key.c \
	userland/desktop/terminal/settings-hosts.c \
	userland/desktop/terminal/search.c \
	userland/desktop/picture/color-glyph.c \
	userland/base/ssh/ssh-key.c \
	userland/base/ssh/ssh-crypto.c \
	userland/base/ssh/ssh-bcrypt.c \
	userland/base/ssh/ssh-buf.c \
	userland/base/ssh/ssh-config.c \
	userland/base/ssh/ssh-hostfile.c \
	userland/base/ssh/ssh-common.c

# The license of OpenBSD's bcrypt_pbkdf, whose steps ssh-bcrypt.c follows.
KEILAND_TERMINAL_DATA := /usr/share/licenses/ssh/bcrypt_pbkdf-LICENSE=userland/base/ssh/bcrypt_pbkdf-LICENSE

$(eval $(call USERLAND_PACKAGE,terminal,terminal - Wayland terminal,x86_64,y,basic,$(KEILAND_TERMINAL_SOURCES),y,desktop,desktop/terminal,desktop/libvulkan desktop/libwayland desktop/libkeiland desktop/libtruetype desktop/libpng base/libz base/libcrypto,0755,program,$(KEILAND_TERMINAL_DATA),,usr/bin))
