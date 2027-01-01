#!/bin/sh
# Builds and runs tests/audiod-call-recording-host-test.c (who may record
# while a call is set) with audiod's own parts, under AddressSanitizer and
# UndefinedBehaviorSanitizer, from the top of the tree.
# Last line: audiod-call-recording-host-test: PASS or FAIL.
#   sh tests/audiod-call-recording-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=audiod-call-recording-host-test
work=${1:-build/tmp/audiod-call-recording}
mkdir -p "$work"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -DAUDIOD_HOST_TEST -Wall -Wextra -Werror -Wno-clobbered -O1 -g \
	-fsanitize=address,undefined -fno-sanitize-recover=all -I. -Iinclude "tests/$name.c" \
	userland/base/audiod/mix.c userland/base/audiod/device.c userland/base/audiod/route.c \
	userland/base/audiod/asrc.c -lm -o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$work/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
