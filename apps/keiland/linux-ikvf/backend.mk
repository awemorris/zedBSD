# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

KEILAND_LINUX_BACKEND_SOURCES := \
	userland/desktop/wayland/backend/backend.c \
	userland/desktop/wayland/backend/media/media.c \
	userland/desktop/wayland/backend/print/print.c \
	userland/desktop/wayland/backend/machine/machine.c \
	userland/desktop/wayland/backend/machine/filesystems.c \
	userland/desktop/wayland/backend/machine/users.c \
	userland/desktop/wayland/backend/machine/mounts.c \
	userland/desktop/wayland/backend/machine/mounts-mntent.c \
	userland/desktop/wayland/backend/machine/time-zone.c \
	userland/desktop/wayland/backend/unsupported/install-unsupported.c \
	apps/keiland/linux/backend/users-linux.c \
	apps/keiland/linux/backend/wpa/network-wpa.c \
	apps/keiland/linux/backend/wpa/network-config-wpa.c \
	apps/keiland/linux/backend/network-link-linux.c \
	apps/keiland/linux/backend/monitor-linux.c \
	apps/keiland/linux/backend/audio-linux.c \
	apps/keiland/linux/backend/audio-stream-linux.c \
	apps/keiland/linux/backend/audio/pump.c \
	apps/keiland/linux/backend/power-linux.c \
	apps/keiland/linux/backend/unsupported/events-unsupported.c \
	apps/keiland/linux/backend/unsupported/account-unsupported.c \
	apps/keiland/linux/backend/unsupported/backlight-unsupported.c \
	apps/keiland/linux/backend/unsupported/volume-unsupported.c \
	apps/keiland/linux/backend/unsupported/accounts-unsupported.c \
	apps/keiland/linux/backend/unsupported/online-unsupported.c \
	apps/keiland/linux/backend/bluetooth-linux.c \
	apps/keiland/linux/backend/unsupported/phone-unsupported.c \
	apps/keiland/linux/backend/unsupported/sharing-unsupported.c \
	apps/keiland/linux/backend/session/session-none.c \
	apps/keiland/linux/backend/dbus-linux.c \
	apps/keiland/linux/backend/notify-linux.c \
	apps/keiland/linux/backend/seat-linux.c \
	apps/keiland/linux-ikvf/seat-ikvf.c \
	apps/keiland/linux/backend/evdev/input-evdev.c \
	userland/desktop/wayland/backend/zedbsd/display-zedbsd.c \
	apps/keiland/linux/backend/peer-linux.c \
	userland/desktop/wayland/backend/zedbsd/gpu-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/gpu-buffer-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/overlay-zedbsd.c \
	apps/keiland/linux/backend/shared-memory-linux.c

$(eval $(call KEILAND_LINUX_STATIC,keiland-backend,libkeiland-backend.a,$(KEILAND_LINUX_BACKEND_SOURCES)))
