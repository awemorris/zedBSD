#!/bin/sh
# Checks the vector instructions of WebAssembly's code units (vm/raw-vector.c),
# with units assembled by hand, linked against the Linux host libbrowser
# objects; the loop of the vector instructions is compiled here under UBSan, so
# that a lane or a byte past an array is caught.
# Last line: browser-wasm-raw-vector-host-test: PASS or FAIL.
#   sh tests/browser-wasm-raw-vector-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-wasm-raw-vector}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
name=browser-wasm-raw-vector-host-test
mkdir -p "$out"
[ -f "$library" ] || { echo "$name: FAIL (no $library)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

link=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$build" -n \
    -W "$build/obj/userland/desktop/libbrowser/vm/object.o" "$library" 2>/dev/null |
    grep -- '-soname,libbrowser.so ')
[ -n "$link" ] || { echo "$name: FAIL (no link command for $library)"; exit 1; }
objects=
libraries=
for word in $link; do
	case $word in
	*/vm/raw-vector.o) ;;
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

cc=${CC:-cc}
checks="-fsanitize=undefined -fno-sanitize-recover=all"

# shellcheck disable=SC2086
$cc -std=gnu17 -D_GNU_SOURCE -O2 -g -fwrapv -Wall -Wextra -Werror $checks $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
    -c userland/desktop/libbrowser/vm/raw-vector.c -o "$out/raw-vector.o" ||
	{ echo "$name: FAIL (build of the vector loop)"; exit 1; }
# shellcheck disable=SC2086
$cc -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $checks $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
    tests/browser-wasm-raw-vector-host-test.c "$out/raw-vector.o" $objects $libraries -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 300 "$out/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
