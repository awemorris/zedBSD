#!/bin/sh
# Checks storage/download-name.c linked alone with the buffers, the UTF
# reading and the POSIX file layer: the names a download is given and the way
# it is put in a folder without writing over what is there.
# Last line: browser-download-name-host-test: PASS or FAIL.
#   sh tests/browser-download-name-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-download-name-host-test}
name=browser-download-name-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc_plain=${CC:-clang}
L=userland/desktop/libbrowser
sources="$L/storage/download-name.c $L/base/os-file-posix.c $L/base/buffer.c $L/base/utf.c $L/base/thread.c $L/base/once.c userland/tests/browser-threads/threads-posix.c"
includes="-I. -Iapps/keiland/include -I$L"
cflags="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror"

"$cc_plain" $cflags $includes tests/browser-download-name-host-test.c $sources -lpthread -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}
if timeout 120 "$work/test" "$work"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
