# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

KEILAND_RECORDER_SOURCES := \
	userland/desktop/recorder/main.c \
	userland/desktop/recorder/video.c \
	userland/desktop/recorder/output.c \
	userland/desktop/recorder/rate.c \
	userland/desktop/recorder/record-wire.c \
	userland/desktop/recorder/sound.c \
	userland/desktop/recorder/sound-line.c \
	userland/desktop/recorder/audio-source.c

$(eval $(call USERLAND_PACKAGE,keiland-recorder,keiland-recorder - Screen recorder,*,n,basic,$(KEILAND_RECORDER_SOURCES),y,desktop,desktop/recorder,desktop/libmedia,0755,program,,,usr/libexec))
