# The zedBSD side of libkeiland-backend: the compositor's
# operating system, linked into the compositor.  This fragment is not a package Makefile (the top-level
# Makefile includes every userland/*/*/Makefile as a package); the compositor's Makefile includes it.  Nothing
# else links it: libkeiland reaches the system only through the compositor.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
KL_BACKEND_ZEDBSD_SOURCES := userland/desktop/wayland/backend/backend.c userland/desktop/wayland/backend/media/media.c \
	userland/desktop/wayland/backend/print/print.c \
	userland/desktop/wayland/backend/machine/machine.c \
	userland/desktop/wayland/backend/machine/filesystems.c \
	userland/desktop/wayland/backend/machine/users.c \
	userland/desktop/wayland/backend/machine/mounts.c \
	userland/desktop/wayland/backend/machine/mounts-mntent.c \
	userland/desktop/wayland/backend/machine/time-zone.c \
	userland/desktop/wayland/backend/zedbsd/install-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/network-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/network-link-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/monitor-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/audio-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/daemon-link-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/audio-stream-zedbsd.c \
	userland/base/net/protocol.c userland/base/net/wifi-conf.c userland/base/net/wifi-store.c userland/base/net/netconf.c \
	userland/desktop/wayland/backend/zedbsd/sharing-zedbsd.c userland/base/common/sha256.c \
	userland/desktop/wayland/backend/zedbsd/power-zedbsd.c userland/desktop/wayland/backend/zedbsd/power-outcome.c \
	userland/desktop/wayland/backend/zedbsd/backlight-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/volume-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/accounts-zedbsd.c userland/desktop/accountd/protocol.c \
	userland/desktop/wayland/backend/zedbsd/online-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/bluetooth-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/phone-zedbsd.c userland/desktop/libmms/mms.c \
	userland/desktop/wayland/backend/zedbsd/events-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/account-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/session-zedbsd.c \
	userland/desktop/wayland/backend/unsupported/seat-unsupported.c \
	userland/desktop/wayland/backend/unsupported/notify-unsupported.c \
	userland/desktop/wayland/backend/zedbsd/input-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/display-zedbsd.c \
	userland/desktop/wayland/backend/peer/peer-getpeereid.c \
	userland/desktop/wayland/backend/peer/peer-program-sysctl.c \
	userland/desktop/wayland/backend/zedbsd/peer-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/gpu-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/gpu-buffer-zedbsd.c \
	userland/desktop/wayland/backend/zedbsd/overlay-zedbsd.c \
	userland/desktop/wayland/backend/shared-memory/shared-memory-posix.c
