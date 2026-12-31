#!/bin/sh
# Links tests/browser-lazy-global-host-test.c with the engine's objects of the
# Linux host's libbrowser.so (built first by
#   make -f apps/browser/linux/Makefile browser
# whose link command names them: the library itself shows only the browser_
# calls) and runs it, from the top of the tree.  Temporary files go under
# TMPDIR, or build/tmp.  Last line: PASS or FAIL.
# MIKUSCAPE_LINUX_BUILD names another build of it, and MIKUSCAPE_LINUX_SANITIZE
# the sanitizers that build has (as for the make command).
#   sh tests/browser-lazy-global-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-lazy-global}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
sanitize=${MIKUSCAPE_LINUX_SANITIZE:+-fsanitize=$MIKUSCAPE_LINUX_SANITIZE}
mkdir -p "$out"
[ -f "$library" ] || { echo "FAIL (no $library: build the Linux browser first)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "FAIL (heap)"; exit 1; }

# The library's link command, as make would run it again, gives its objects and libraries.
link=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$build" -n -W "$build/obj/userland/desktop/libbrowser/vm/object.o" "$library" 2>/dev/null |
	grep -- '-soname,libbrowser.so ')
[ -n "$link" ] || { echo "FAIL (no link command for $library)"; exit 1; }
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
    -I. -Iapps/keiland/include -I$build/include -Iuserland/desktop/libbrowser \
    tests/browser-lazy-global-host-test.c $objects $libraries -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 120 "$out/test"
