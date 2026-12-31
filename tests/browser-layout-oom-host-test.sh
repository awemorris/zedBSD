#!/bin/sh
# Links tests/browser-layout-oom-host-test.c against the Linux host libbrowser
# objects and checks that a layout that fails part way (also the pass made
# again for a query container's size) leaves no freed box in the page's index.
# Last line: browser-layout-oom-host-test: PASS or FAIL.
#   sh tests/browser-layout-oom-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build="${BUILD_DIR:-$root/build/browser-linux}"
library="$build/lib/libbrowser.so"
out="${1:-$root/build/tmp/browser-layout-oom}"
mkdir -p "$out"

cd "$root"
make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
	{ echo "browser-layout-oom-host-test: FAIL (engine build, see $out/make.log)"; exit 1; }

font=$(find /usr/share/fonts -name 'DejaVuSans.ttf' 2>/dev/null | head -n 1)
if [ -z "$font" ]; then
	font=$(find /usr/share/fonts -name '*.ttf' 2>/dev/null | head -n 1)
fi
if [ -z "$font" ]; then
	echo "SKIP: no system TTF font"
	exit 0
fi

cd "$root"
rel_build="${build#$root/}"
link=$(make -s -f apps/browser/linux/Makefile -n \
	CC="${CC:-cc}" \
	MIKUSCAPE_LINUX_BUILD="$rel_build" \
	MIKUSCAPE_LINUX_SANITIZE="${MIKUSCAPE_LINUX_SANITIZE:-}" \
	-W "$rel_build/obj/userland/desktop/libbrowser/page/fonts.o" "$rel_build/lib/libbrowser.so" 2>/dev/null |
	grep -- '-soname,libbrowser.so ')
if [ -z "$link" ]; then
	echo "browser-layout-oom-host-test: FAIL (no link command)" >&2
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

san_flags=
if [ -n "${MIKUSCAPE_LINUX_SANITIZE:-}" ]; then
	san_flags="-fsanitize=$MIKUSCAPE_LINUX_SANITIZE -shared-libsan"
fi

# The heap the engine was built with.
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "browser-layout-oom-host-test: FAIL (heap)"; exit 1; }

# shellcheck disable=SC2086
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
	-I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
	$san_flags -Wl,--wrap=malloc -Wl,--wrap=layout_build_reusing \
	tests/browser-layout-oom-host-test.c $objects $libraries -o "$out/test"

"$out/test" "$font"
