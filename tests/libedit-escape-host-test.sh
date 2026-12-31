#!/bin/sh
# Builds and runs tests/libedit-escape-host-test.c (the line editor on the
# escape sequences of keys) under AddressSanitizer and
# UndefinedBehaviorSanitizer.
#
#   sh tests/libedit-escape-host-test.sh [WORKDIR]
#
# WORKDIR defaults to build/tmp/libedit-escape.  The last line is
# `libedit-escape: PASS` or FAIL; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/libedit-escape}
mkdir -p "$work" || exit 2
timeout 300 cc -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-Iuserland/base/libedit -I. \
	tests/libedit-escape-host-test.c -o "$work/test" || exit 2
if ASAN_OPTIONS=detect_leaks=0 timeout 60 "$work/test" </dev/null
then
	echo "libedit-escape: PASS"
	exit 0
fi
echo "libedit-escape: FAIL"
exit 1
