#!/bin/sh
# Builds and runs tests/libjpeg-scan-limit-host-test.c against the tree's
# libjpeg sources in both an -O2 timing build and an ASan/UBSan build.
# Last line: libjpeg-scan-limit-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd -P)
work=${1:-$root/build/tmp/libjpeg-scan-limit}
name=libjpeg-scan-limit-host-test
mkdir -p "$work/include" || { echo "$name: FAIL (mkdir)"; exit 1; }
ln -sfn "$root/include/libc/jpeglib.h" "$work/include/jpeglib.h"

cc=${CC:-cc}
lib_sources="userland/desktop/libjpeg/*.c userland/desktop/libjpeg/parts/*.c"
failed=0

# Plain -O2 build for timing and functional checks.
if $cc -std=gnu17 -O2 -Wall -Wextra -Werror -Wno-format-truncation \
	-I"$work/include" -I. \
	$lib_sources tests/libjpeg-scan-limit-host-test.c \
	-lm -o "$work/test-o2"; then
	"$work/test-o2" || failed=1
else
	echo "FAIL -O2 build"
	failed=1
fi

# Sanitizer build (skips repeating the 4096x4096x5000 timing loops if needed,
# or runs functional + reuse + custom-resync checks under ASan/UBSan).
if $cc -std=gnu17 -O1 -g -Wall -Wextra -Werror -Wno-format-truncation \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$work/include" -I. \
	$lib_sources tests/libjpeg-scan-limit-host-test.c \
	-lm -o "$work/test-san"; then
	"$work/test-san" --skip-bench || failed=1
else
	echo "FAIL sanitizer build"
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
