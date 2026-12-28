#!/bin/sh
# Builds tests/libkeiland-secret-undo-host-test.c with libkeiland's
# field.c (included by the test) and runs it, from the top of the tree.
# Only the functions the test reaches are linked.  Last line: PASS or FAIL.
#   sh tests/libkeiland-secret-undo-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/libkeiland-secret-undo}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined --param asan-globals=0 \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Iapps/keiland/include -I. tests/libkeiland-secret-undo-host-test.c \
    userland/desktop/libkeiland/ui/input.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
