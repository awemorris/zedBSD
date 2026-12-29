#!/bin/sh
# Builds and runs tests/libvulkan-monotonic-wait-host-test.c for both
# wsi-display.c and wsi-swapchain.c, plus negative controls that strip
# pthread_condattr_setclock from copies under WORKDIR.
#
#   sh tests/libvulkan-monotonic-wait-host-test.sh [WORKDIR]
#
# Nothing is removed: built files stay in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libvulkan-monotonic-wait}
CC=${CC:-cc}

mkdir -p "$WORK/vulkan-include" "$WORK/broken"
[ -e "$WORK/vulkan-include/vulkan" ] || ln -s "$ROOT/include/libc/vulkan" "$WORK/vulkan-include/vulkan"

build_case() {
	out=$1
	extra_inc=$2
	extra_def=$3

	if [ -n "$extra_inc" ]; then
		"$CC" -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror \
		    -ffunction-sections -fdata-sections -Wl,--gc-sections \
		    $extra_def \
		    -I"$extra_inc" \
		    -I"$WORK/vulkan-include" -I"$ROOT/include" -I"$ROOT" \
		    -I"$ROOT/userland/desktop/libvulkan" \
		    "$ROOT/tests/libvulkan-monotonic-wait-host-test.c" \
		    -pthread -Wl,--unresolved-symbols=ignore-all -o "$out"
	else
		"$CC" -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror \
		    -ffunction-sections -fdata-sections -Wl,--gc-sections \
		    $extra_def \
		    -I"$WORK/vulkan-include" -I"$ROOT/include" -I"$ROOT" \
		    -I"$ROOT/userland/desktop/libvulkan" \
		    "$ROOT/tests/libvulkan-monotonic-wait-host-test.c" \
		    -pthread -Wl,--unresolved-symbols=ignore-all -o "$out"
	fi
}

make_broken_copy() {
	src=$1
	dst=$2

	grep -v 'pthread_condattr_setclock' "$src" > "$dst"
	if cmp -s "$src" "$dst"; then
		echo "negative control copy did not strip pthread_condattr_setclock from $src"
		return 1
	fi
	return 0
}

# Positive case 1: wsi-display.c with CLOCK_MONOTONIC.
if ! build_case "$WORK/display-pass" "" ""; then
	echo "wsi-display positive test DID NOT BUILD"
	exit 1
fi
if ! timeout 20 "$WORK/display-pass"; then
	echo "wsi-display positive test FAILED"
	exit 1
fi

# Positive case 2: wsi-swapchain.c with CLOCK_MONOTONIC.
if ! build_case "$WORK/swapchain-pass" "" "-DTEST_WSI_SWAPCHAIN"; then
	echo "wsi-swapchain positive test DID NOT BUILD"
	exit 1
fi
if ! timeout 20 "$WORK/swapchain-pass"; then
	echo "wsi-swapchain positive test FAILED"
	exit 1
fi

# Negative control 1: wsi-display.c without pthread_condattr_setclock must fail.
if ! make_broken_copy "$ROOT/userland/desktop/libvulkan/wsi-display.c" "$WORK/broken/wsi-display.c"; then
	exit 1
fi
if ! build_case "$WORK/display-broken" "$WORK/broken" ""; then
	echo "wsi-display negative control DID NOT BUILD"
	exit 1
fi
if timeout 20 "$WORK/display-broken"; then
	echo "wsi-display negative control UNEXPECTEDLY PASSED"
	exit 1
fi
echo "negative control (wsi-display): failed as expected"

# Negative control 2: wsi-swapchain.c without pthread_condattr_setclock must fail.
if ! make_broken_copy "$ROOT/userland/desktop/libvulkan/wsi-swapchain.c" "$WORK/broken/wsi-swapchain.c"; then
	exit 1
fi
if ! build_case "$WORK/swapchain-broken" "$WORK/broken" "-DTEST_WSI_SWAPCHAIN"; then
	echo "wsi-swapchain negative control DID NOT BUILD"
	exit 1
fi
if timeout 20 "$WORK/swapchain-broken"; then
	echo "wsi-swapchain negative control UNEXPECTEDLY PASSED"
	exit 1
fi
echo "negative control (wsi-swapchain): failed as expected"

echo "libvulkan-monotonic-wait-host-test: PASS"
exit 0
