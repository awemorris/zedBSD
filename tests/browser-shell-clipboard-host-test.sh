#!/bin/sh
# Builds the Browser App's shell/clipboard.c with
# tests/browser-shell-clipboard-host-test.c for the Linux host, with ASan and
# UBSan, and runs it, from the top of the tree.  The headers the shell
# includes come from the Linux build of the browser.
# Last line: browser-shell-clipboard-host-test: PASS or FAIL.
#   sh tests/browser-shell-clipboard-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-shell-clipboard}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
make -f apps/browser/linux/Makefile -j2 CC="${CC:-clang}" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
flags="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iapps/keiland/include -Ibuild/browser-linux/include -Iuserland/desktop/browser"
${CC:-clang} $flags userland/desktop/browser/shell/clipboard.c tests/browser-shell-clipboard-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 120 "$out/test"
