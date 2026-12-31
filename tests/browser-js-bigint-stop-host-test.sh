#!/bin/sh
# Checks that BigInt's long loops and the compile of a huge BigInt literal or
# key leave soon when another thread asks the task to end (vm/bigint.c,
# js/compile_expr.c), linked against the Linux host libbrowser objects.
# Last line: browser-js-bigint-stop-host-test: PASS or FAIL.
#   sh tests/browser-js-bigint-stop-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-js-bigint-stop}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
sanitize=${MIKUSCAPE_LINUX_SANITIZE:+-fsanitize=$MIKUSCAPE_LINUX_SANITIZE}
name=browser-js-bigint-stop-host-test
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
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

# shellcheck disable=SC2086
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $sanitize $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
    tests/browser-js-bigint-stop-host-test.c $objects $libraries -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 300 "$out/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
