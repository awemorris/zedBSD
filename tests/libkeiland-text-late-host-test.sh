#!/bin/sh
# Builds and runs tests/libkeiland-text-late-host-test.c (an input method's
# text that was on its way while the program's text input moved to another
# field) with libkeiland's text-input.c, under AddressSanitizer and
# UndefinedBehaviorSanitizer, from the top of the tree.
# Last line: libkeiland-text-late-host-test: PASS or FAIL.
#
#   sh tests/libkeiland-text-late-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=libkeiland-text-late-host-test
work=${1:-build/tmp/libkeiland-text-late}
mkdir -p "$work"
# (Symbols of the libraries that are not linked are never reached by the cases.)
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iuserland/desktop/libkeiland/ui -Iapps/keiland/include -no-pie -Wl,--unresolved-symbols=ignore-all \
	"tests/$name.c" userland/desktop/libkeiland/ui/text-input.c userland/desktop/libkeiland/ui/chrome-none.c -lm -o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$work/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
