#!/bin/sh
# Checks the WebGPU tables and arithmetic (libbrowser/webgpu/format.c,
# limits.c and texture.c) linked alone, under ASan and UBSan: the formats, the
# features, the limits and the rules of textures, views and copies, each with
# an example that keeps it and one that breaks it.
# WEBGPU_FORMATS names a file of the formats' properties, and WEBGPU_IDL the
# interface file of WebGPU; each comparison is skipped without its file.
# Last line: browser-webgpu-tables-host-test: PASS or FAIL.
#   sh tests/browser-webgpu-tables-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webgpu-tables-host-test}
name=browser-webgpu-tables-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory"
cflags="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

"$cc" $cflags $includes -c "$directory/webgpu/format.c" -o "$work/format.o" &&
"$cc" $cflags $includes -c "$directory/webgpu/limits.c" -o "$work/limits.o" &&
"$cc" $cflags $includes -c "$directory/webgpu/texture.c" -o "$work/texture.o" &&
"$cc" $cflags $includes -c tests/browser-webgpu-tables-host-test.c -o "$work/test.o" &&
"$cc" $cflags "$work/test.o" "$work/format.o" "$work/limits.o" "$work/texture.o" -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}

ASAN_OPTIONS=detect_leaks=1 timeout 900 "$work/test"
status=$?
if [ "$status" -ne 0 ]; then
	echo "$name: FAIL (exit $status)"
fi
exit "$status"
