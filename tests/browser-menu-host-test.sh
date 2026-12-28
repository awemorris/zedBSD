#!/bin/sh
# Builds tests/browser-menu-host-test.c with the browser shell's menu.c,
# window.c and titlebar.c (libkeiland stubbed) and runs it, from the top of
# the tree.  Last line: PASS or FAIL.
#   sh tests/browser-menu-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-menu}
mkdir -p "$out"
shell=userland/desktop/browser/shell
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -Iapps/keiland/include -I. -Iuserland/desktop/browser tests/browser-menu-host-test.c \
    "$shell/menu.c" "$shell/window.c" "$shell/titlebar.c" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" >"$out/log" 2>&1
status=$?
cat "$out/log"
# The words typed into the location (their mark) are written in no line.
if grep -q zqsecret "$out/log"; then
	echo "FAIL (a typed text was written)"
	exit 1
fi
exit $status
