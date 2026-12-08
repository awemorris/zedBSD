#!/bin/sh
# zedBSD: starts Chromium on the Keiland desktop.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# The GPU runs in the browser's process (a Keiland surface belongs to the
# process of its window), through ANGLE on the system's Vulkan.  The profile
# is kept under the user's home.  Arguments given to this command are passed
# on, after these, so a later flag of the same name wins.

export GOOGLE_API_KEY="${GOOGLE_API_KEY:-no}"

CHROMIUM_LANG=""
CHROMIUM_LOCALE=""
KEILAND_CONF="${XDG_CONFIG_HOME:-${HOME:-/tmp}/.config}/keiland/desktop.conf"
if [ -r "$KEILAND_CONF" ]; then
	UI_LANG="$(sed -n 's/^ui\.language=//p' "$KEILAND_CONF" | tail -n 1)"
	case "$UI_LANG" in
	0) CHROMIUM_LANG="en-US"; CHROMIUM_LOCALE="en_US.UTF-8" ;;
	1) CHROMIUM_LANG="ja"; CHROMIUM_LOCALE="ja_JP.UTF-8" ;;
	2) CHROMIUM_LANG="fr"; CHROMIUM_LOCALE="fr_FR.UTF-8" ;;
	3) CHROMIUM_LANG="es"; CHROMIUM_LOCALE="es_ES.UTF-8" ;;
	4) CHROMIUM_LANG="de"; CHROMIUM_LOCALE="de_DE.UTF-8" ;;
	5) CHROMIUM_LANG="zh-CN"; CHROMIUM_LOCALE="zh_CN.UTF-8" ;;
	esac
fi
if [ -z "$CHROMIUM_LANG" ]; then
	SYS_LOCALE="${LC_ALL:-${LC_MESSAGES:-${LANG:-en_US.UTF-8}}}"
	case "$SYS_LOCALE" in
	ja*) CHROMIUM_LANG="ja"; CHROMIUM_LOCALE="$SYS_LOCALE" ;;
	fr*) CHROMIUM_LANG="fr"; CHROMIUM_LOCALE="$SYS_LOCALE" ;;
	es*) CHROMIUM_LANG="es"; CHROMIUM_LOCALE="$SYS_LOCALE" ;;
	de*) CHROMIUM_LANG="de"; CHROMIUM_LOCALE="$SYS_LOCALE" ;;
	zh_TW*|zh-TW*) CHROMIUM_LANG="zh-TW"; CHROMIUM_LOCALE="$SYS_LOCALE" ;;
	zh*) CHROMIUM_LANG="zh-CN"; CHROMIUM_LOCALE="$SYS_LOCALE" ;;
	*) CHROMIUM_LANG="en-US"; CHROMIUM_LOCALE="$SYS_LOCALE" ;;
	esac
fi
export LANG="${CHROMIUM_LOCALE}"
export LANGUAGE="${CHROMIUM_LANG}"

# Chromium reads only the last --enable-features, so every feature goes in
# one list.  On the small riscv64 boards (the VisionFive 2) the compositor
# keeps tiles outside the viewport only within 500 pixels of it instead of
# 3000 (Chromium's own SmallerInterestArea): less raster work and memory for
# what is not on the screen, at the cost of blank tiles in a fast scroll.
#
# The build's ZedBsdDeferMediaPlayUntilLoad, which held back a video's start
# until the page had loaded, is switched off: on the VisionFive 2 a page's
# load took as long with the video held back as without it.
CHROMIUM_FEATURES="Vulkan,VulkanFromANGLE,DefaultANGLEVulkan"
CHROMIUM_DISABLED="ZedBsdDeferMediaPlayUntilLoad"
case "$(uname -m 2>/dev/null)" in
riscv64) CHROMIUM_FEATURES="${CHROMIUM_FEATURES},SmallerInterestArea" ;;
esac

exec /usr/lib/chromium/chrome \
	--lang="${CHROMIUM_LANG}" \
	--in-process-gpu \
	--ozone-platform=keiland \
	--use-gl=angle \
	--use-angle=vulkan \
	--use-vulkan=native \
	--enable-features="${CHROMIUM_FEATURES}" \
	--disable-features="${CHROMIUM_DISABLED}" \
	--ignore-gpu-blocklist \
	--no-first-run \
	--no-default-browser-check \
	--hide-crash-restore-bubble \
	--user-data-dir="${HOME:-/tmp}/.config/chromium" \
	"$@"
