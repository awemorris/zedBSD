#!/bin/sh
# zedBSD: starts Chromium on the Keiland desktop.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# The GPU runs in the browser's process (a Keiland surface belongs to the
# process of its window), through ANGLE on the system's Vulkan.  The profile
# is kept under the user's home.  Arguments given to this command are passed
# on, after these, so a later flag of the same name wins.

export GOOGLE_API_KEY="${GOOGLE_API_KEY:-no}"
export GOOGLE_DEFAULT_CLIENT_ID="${GOOGLE_DEFAULT_CLIENT_ID:-no}"
export GOOGLE_DEFAULT_CLIENT_SECRET="${GOOGLE_DEFAULT_CLIENT_SECRET:-no}"

exec /usr/lib/chromium/chrome \
	--in-process-gpu \
	--ozone-platform=keiland \
	--use-gl=angle \
	--use-angle=vulkan \
	--use-vulkan=native \
	--enable-features=Vulkan,VulkanFromANGLE,DefaultANGLEVulkan \
	--ignore-gpu-blocklist \
	--no-first-run \
	--no-default-browser-check \
	--user-data-dir="${HOME:-/tmp}/.config/chromium" \
	"$@"
