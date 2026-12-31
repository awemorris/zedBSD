#!/bin/sh
# Builds and runs tests/terminal-words-host-test.c (Terminal's words: the
# catalogs complete in the five languages, and the menus sent in them) with
# Terminal's menu.c and libkeiland's translate.c, under AddressSanitizer and
# UndefinedBehaviorSanitizer, from the top of the tree.
# Last line: terminal-words: PASS or FAIL.
#
#   sh tests/terminal-words-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/terminal-words}
mkdir -p "$work"
U=userland/desktop
T=$U/terminal
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I$T -I. -Iapps/keiland/include -I$U/libtruetype -I$U/libkeiland \
	tests/terminal-words-host-test.c $T/menu.c $U/libkeiland/translate.c \
	-o "$work/test" ||
	{ echo "terminal-words: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$work/test" $U/locale > "$work/test.log" 2>&1
status=$?
grep -v '^ZTERM ' "$work/test.log"
[ "$status" -eq 0 ] || { echo "terminal-words: FAIL"; exit 1; }
