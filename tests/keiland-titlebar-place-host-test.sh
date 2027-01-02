#!/bin/sh
# Builds and runs tests/keiland-titlebar-place-host-test.c, the placing of the
# title bar's controls of the layer for a plain Wayland compositor
# (apps/libkeiland/linux/titlebar-place.c), under ASan+UBSan.
#
#   sh tests/keiland-titlebar-place-host-test.sh [OUTDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$PWD
name=keiland-titlebar-place-host-test
out=${1:-build/tmp/keiland-titlebar-place}
mkdir -p "$out/inc"

ln -sfn "$root/include/libc/keiland" "$out/inc/keiland"

${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -I"$out/inc" "tests/$name.c" apps/libkeiland/linux/titlebar-place.c -o "$out/test" > "$out/build.log" 2>&1 || {
	cat "$out/build.log"
	echo "$name: FAIL (build)"
	exit 1
}

timeout 60 "$out/test" > "$out/run.log" 2>&1 || {
	cat "$out/run.log"
	echo "$name: FAIL (run)"
	exit 1
}

cat "$out/run.log"
