#!/bin/sh
# Checks the layouts of one object alone (vm/shape.c) against a plain table of
# their slots, their changes in a new cell once a cache knows them, what they
# do without memory and what the heap counts for them, linked against the
# Linux host libbrowser objects with the C library's allocations wrapped.
# Last line: browser-shape-own-host-test: PASS or FAIL.
#   sh tests/browser-shape-own-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-shape-own}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
sanitize=${MIKUSCAPE_LINUX_SANITIZE:+-fsanitize=$MIKUSCAPE_LINUX_SANITIZE}
name=browser-shape-own-host-test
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
    -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc \
    tests/browser-shape-own-host-test.c $objects $libraries -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 300 "$out/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
