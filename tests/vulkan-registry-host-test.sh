#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Host verification of the Vulkan API headers generated from the Khronos
# XML registries.
#
# Requires:
#   VULKAN_REGISTRY_DIR  directory containing vk-1.3.269.xml, vk-1.4.309.xml,
#                        video-1.4.309.xml, vk-1.4.317.xml and video-1.4.317.xml
#   VULKAN_BASELINE      directory containing the baseline include/libc/vulkan
#                        headers (or a git-archive tree containing
#                        include/libc/vulkan/)

set -eu

TOP="$(cd "$(dirname "$0")/.." && pwd)"

if [ -z "${VULKAN_REGISTRY_DIR:-}" ] || [ ! -d "${VULKAN_REGISTRY_DIR}" ]; then
	echo "vulkan-registry-host-test: 未実施 (VULKAN_REGISTRY_DIR is not set or missing)" >&2
	exit 2
fi

for f in vk-1.3.269.xml vk-1.4.309.xml video-1.4.309.xml vk-1.4.317.xml video-1.4.317.xml; do
	if [ ! -f "${VULKAN_REGISTRY_DIR}/${f}" ]; then
		echo "vulkan-registry-host-test: 未実施 (missing ${VULKAN_REGISTRY_DIR}/${f})" >&2
		exit 2
	fi
done

if [ -z "${VULKAN_BASELINE:-}" ] || [ ! -d "${VULKAN_BASELINE}" ]; then
	echo "vulkan-registry-host-test: 未実施 (VULKAN_BASELINE is not set or missing)" >&2
	exit 2
fi

BASELINE_DIR="${VULKAN_BASELINE}"
if [ ! -f "${BASELINE_DIR}/vulkan_core.h" ] && [ -f "${BASELINE_DIR}/include/libc/vulkan/vulkan_core.h" ]; then
	BASELINE_DIR="${BASELINE_DIR}/include/libc/vulkan"
fi

if [ ! -f "${BASELINE_DIR}/vulkan_core.h" ]; then
	echo "vulkan-registry-host-test: 未実施 (vulkan_core.h not found under VULKAN_BASELINE)" >&2
	exit 2
fi

exec /usr/bin/python3 -I "${TOP}/tests/vulkan-registry-host-test.py" \
	--registry-dir "${VULKAN_REGISTRY_DIR}" \
	--baseline "${BASELINE_DIR}" \
	--target "${TOP}/include/libc/vulkan" \
	--workdir "${TOP}/build/tmp/vulkan-registry-host-test" \
	"$@"
