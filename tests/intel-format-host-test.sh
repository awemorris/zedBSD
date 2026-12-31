#!/bin/sh
# Builds and runs tests/intel-format-host-test.c for the i915 and the xe
# Vulkan executors: the formats they say a sampler filters.
#
#   sh tests/intel-format-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/intel-format.XXXXXX")}
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
flags="-std=gnu11 -O1 -g -D_POSIX_C_SOURCE=200809L -DKERN_USER_ABI_LP64 -include time.h -Wall -Wextra -Werror \
	-Wno-unused-function -ffunction-sections -fdata-sections -Wl,--gc-sections"

# Each driver on its own, with its table of formats; the linker drops what no check reaches.
status=0
for driver in i915 xe; do
	define=-DTEST_I915
	formats=vk-state.c
	if [ "$driver" = xe ]; then
		define=-DTEST_XE
		formats=vk-format.c
	fi
	timeout 300 $CC $flags $define -I"$repo/include" -I"$repo/src" -I"$repo" \
		-o "$out/$driver" "$repo/tests/intel-format-host-test.c" \
		"$repo/src/drivers/gpu/$driver/vk/$formats"
	if timeout 60 "$out/$driver"; then
		echo "PASS intel-format-host-test $driver"
	else
		echo "FAIL intel-format-host-test $driver"
		status=1
	fi
done
exit $status
