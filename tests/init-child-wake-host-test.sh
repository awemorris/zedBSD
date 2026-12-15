#!/bin/sh
# Builds and runs tests/init-child-wake-host-test.c with init's child-wake.c
# (userland/base/init/child-wake.c, unchanged) under ASan and UBSan, from the
# top of the tree.  CHILD_WAKE_C names another copy of child-wake.c (the
# mutation check uses it).  Last line: PASS or FAIL.
#   sh tests/init-child-wake-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/init-child-wake}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iuserland/base/init \
    ${CHILD_WAKE_C:-userland/base/init/child-wake.c} \
    tests/init-child-wake-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 120 "$out/test"
