#!/bin/sh
# Links tests/browser-window-open-host-test.c against the Linux host libbrowser
# objects and checks the window a page's script is handed by window.open(), with the
# pages of tests/browser-window-open-pages/.
# Last line: browser-window-open-host-test: PASS or FAIL.
#   sh tests/browser-window-open-host-test.sh [WORK_DIR [repeat]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build="${BUILD_DIR:-$root/build/browser-linux}"
library="$build/lib/libbrowser.so"
out="${1:-$root/build/tmp/browser-window-open}"
name=browser-window-open-host-test
mkdir -p "$out/home"

cd "$root"
rel_build="${build#$root/}"
make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" MIKUSCAPE_LINUX_BUILD="$rel_build" \
	MIKUSCAPE_LINUX_SANITIZE="${MIKUSCAPE_LINUX_SANITIZE:-}" browser >"$out/make.log" 2>&1 ||
	{ echo "$name: FAIL (engine build, see $out/make.log)"; exit 1; }

# The engine's objects, linked into the program so that it can ask the engine what it still holds of the windows.
link=$(make -s -f apps/browser/linux/Makefile -n \
	CC="${CC:-cc}" \
	MIKUSCAPE_LINUX_BUILD="$rel_build" \
	MIKUSCAPE_LINUX_SANITIZE="${MIKUSCAPE_LINUX_SANITIZE:-}" \
	-W "$rel_build/obj/userland/desktop/libbrowser/page/fonts.o" "$rel_build/lib/libbrowser.so" 2>/dev/null |
	grep -- '-soname,libbrowser.so ')
if [ -z "$link" ]; then
	echo "$name: FAIL (no link command)" >&2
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
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

[ -f "$library" ] || { echo "$name: FAIL (no engine)"; exit 1; }

# shellcheck disable=SC2086
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
	-I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
	$san_flags \
	tests/browser-window-open-host-test.c userland/tests/browser-threads/threads-posix.c \
	$objects $libraries -lpthread -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

# Nothing of the user's home is touched, and the pages come from the test's own server on the loopback.  The second run
# turns off the windows' reach of each other.
export HOME="$out/home" XDG_DATA_HOME="$out/home" XDG_CONFIG_HOME="$out/home" XDG_CACHE_HOME="$out/home" \
	XDG_RUNTIME_DIR="$out/home"
BROWSER_POPUP_OPENER=0 timeout 120 "$out/test" old >"$out/off.log" 2>&1 ||
	{ cat "$out/off.log"; echo "$name: FAIL (switch off)"; exit 1; }
unset BROWSER_POPUP_OPENER
timeout 600 "$out/test" ${2:-}
