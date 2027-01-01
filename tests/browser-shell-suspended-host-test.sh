#!/bin/sh
# Builds tests/browser-shell-suspended-host-test.c, which takes the browser
# shell's shell.c whole, with its window.c, and runs it, from the top of the
# tree.  The parts of the shell, libbrowser and libkeiland that the tested
# paths call are stubs of the test; the rest is left unresolved (a call of one
# of them ends the test with a fault).
# Last line: browser-shell-suspended-host-test: PASS or FAIL.
#   sh tests/browser-shell-suspended-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-shell-suspended-host-test
out=${1:-build/tmp/browser-shell-suspended}
mkdir -p "$out" || exit 1
shell=userland/desktop/browser/shell
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-pie -no-pie -Iapps/keiland/include -I. -Iuserland/desktop/browser \
    tests/browser-shell-suspended-host-test.c "$shell/window.c" -Wl,--unresolved-symbols=ignore-all -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$out/test"
status=$?
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
