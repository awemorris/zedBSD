#!/bin/sh
# Builds and runs src/drivers/gpu/i915/tests/display/host-gen9-node-test.c
# (the i915 driver's display/xd9-node.c, included unchanged), from the top
# of the tree: a Gen9 external display gives its EDID, refresh count and list
# of modes, and a presentation changes its mode.
# The functions the test does not reach stay undefined at the link.
# Last line: PASS or FAIL.
#   sh tests/i915-gen9-node-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/i915-gen9-node}
mkdir -p "$out"
${CC:-cc} -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function \
    -DHAL_ARCH_AMD64 -DKERN_USER_ABI_LP64 -DKERN_UAPI_NATIVE \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    -I include -I src -I . \
    src/drivers/gpu/i915/tests/display/host-gen9-node-test.c \
    src/drivers/gpu/i915/display/output-modes.c \
    src/drivers/gpu/display/edid.c src/drivers/gpu/display/link.c \
    src/drivers/gpu/display/modes.c src/drivers/gpu/display/timing.c \
    -o "$out/test" || { echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
status=$?
if [ $status -ne 0 ]; then
	echo "FAIL (status $status)"
	exit 1
fi
echo PASS
