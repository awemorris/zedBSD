#!/bin/sh
# Checks the arithmetic of a view (userland/desktop/preview/view.h): which
# heads are taken, the header's bytes, where each level and frame is in the
# file, and preview_halve (scale.c), under AddressSanitizer and UBSan.
#   sh tests/preview-view-host-test.sh [BUILD_DIR]
# Last line: preview-view-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=preview-view-host-test
out="${1:-$(pwd -P)/build/tmp/$name}"
mkdir -p "$out" || exit 1
P=userland/desktop/preview

# The test with the two sources it checks.
${CC:-cc} -std=gnu17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. tests/$name.c $P/view.c $P/scale.c -o "$out/$name" 2> "$out/build.log" ||
	{ head -5 "$out/build.log"; echo "$name: FAIL (build)"; exit 1; }

if timeout 10 "$out/$name"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
