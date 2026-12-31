#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile), links
# tests/browser-datetime-model-host-test.c against its objects and runs it, from
# the top of the tree.  Last line: browser-datetime-model-host-test: PASS or FAIL.
#   sh tests/browser-datetime-model-host-test.sh [OUT_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-datetime-model}
mkdir -p "$out"
build=build/browser-linux
library=$build/lib/libbrowser.so
make -f apps/browser/linux/Makefile -j3 CC="${CC:-clang}" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
link=$(make -s -f apps/browser/linux/Makefile -n CC="${CC:-clang}" \
	-W "$build/obj/userland/desktop/libbrowser/page/fonts.o" "$library" 2>/dev/null | grep -- '-soname,libbrowser.so ')
if [ -z "$link" ]; then
	echo "browser-datetime-model-host-test: FAIL (no link command)"
	exit 1
fi
objects=
libraries=
for word in $link; do
	case "$word" in
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*|-Wl,--enable-new-dtags) libraries="$libraries $word" ;;
	esac
done

# The test is compiled for the heap the engine was built with.
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "browser-datetime-model-host-test: FAIL (heap)"; exit 1; }

# shellcheck disable=SC2086
${CC:-clang} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
	-I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
	tests/browser-datetime-model-host-test.c $objects $libraries -o "$out/test" ||
	{ echo "browser-datetime-model-host-test: FAIL (build)"; exit 1; }
LC_ALL=en_US.UTF-8 LANG=en_US.UTF-8 timeout 120 "$out/test"
