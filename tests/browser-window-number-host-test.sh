#!/bin/sh
# Links tests/browser-window-number-host-test.c against the Linux host
# libbrowser objects (view/opener.c is built into the test, which reads the
# window registry's rows) and checks that the number reserved for a window a
# page asks for reaches the view made for it, or is given back.
# Last line: browser-window-number-host-test: PASS or FAIL.
#   sh tests/browser-window-number-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build="${BUILD_DIR:-$root/build/browser-linux}"
library="$build/lib/libbrowser.so"
out="${1:-$root/build/tmp/browser-window-number}"
name=browser-window-number-host-test
mkdir -p "$out/home"

cd "$root"
make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
	{ echo "$name: FAIL (engine build, see $out/make.log)"; exit 1; }

rel_build="${build#$root/}"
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
	*/view/opener.o) ;;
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

# shellcheck disable=SC2086
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
	-I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
	$san_flags -Wl,--wrap=view_opener_settle \
	tests/browser-window-number-host-test.c userland/tests/browser-threads/threads-posix.c \
	$objects $libraries -lpthread -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

# The pages' files are written into the work directory, and nothing of the user's home is touched.
HOME="$out/home" XDG_DATA_HOME="$out/home" XDG_CONFIG_HOME="$out/home" XDG_CACHE_HOME="$out/home" \
	XDG_RUNTIME_DIR="$out/home" timeout 300 "$out/test" "$out"
