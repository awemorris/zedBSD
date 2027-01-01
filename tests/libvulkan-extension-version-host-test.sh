#!/bin/sh
# Builds and runs tests/libvulkan-extension-version-host-test.c, the host test
# of the extension dependencies libvulkan asks for, with device.c and with
# instance.c.
#
#   sh tests/libvulkan-extension-version-host-test.sh [WORKDIR]
#
# Nothing is removed: the programs stay in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libvulkan-extension-version}
CC=${CC:-clang}
LIB=$ROOT/userland/desktop/libvulkan
mkdir -p "$WORK/vulkan-include"
[ -e "$WORK/vulkan-include/vulkan" ] || ln -s "$ROOT/include/libc/vulkan" "$WORK/vulkan-include/vulkan"

# Each half with dispatch.c, whose version rule it uses; only the paths the test reaches are kept.
status=0
for half in DEVICE INSTANCE; do
	if ! "$CC" -std=gnu11 -O1 -g -D_GNU_SOURCE -DKERN_USER_ABI_LP64 -Wall -Wextra -Werror -Wno-unused-parameter \
	    -ffunction-sections -fdata-sections -Wl,--gc-sections \
	    -fsanitize=undefined -fno-sanitize-recover=all \
	    -I"$WORK/vulkan-include" -I"$ROOT/include" -I"$ROOT" -I"$LIB" -DTEST_$half \
	    "$ROOT/tests/libvulkan-extension-version-host-test.c" "$LIB/dispatch.c" \
	    -pthread -o "$WORK/test-$half"; then
		echo "the test DID NOT BUILD"
		exit 1
	fi
	echo "== $half"
	timeout 60 "$WORK/test-$half" || status=1
done
exit $status
