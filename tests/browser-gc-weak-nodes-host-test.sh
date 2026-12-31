#!/bin/sh
# Links tests/browser-gc-weak-nodes-host-test.c against the objects of the
# Linux host libbrowser and runs it: event targets that were dispatched an
# event, and nodes that are the keys of a WeakMap whose values refer to them,
# are collected once the page has let go of them; also with every young cell
# moved at every 64th allocation and every body freed as early as it may be.
# Last line: browser-gc-weak-nodes-host-test: PASS or FAIL.
#   sh tests/browser-gc-weak-nodes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
work=${1:-${TMPDIR:-build/tmp}/browser-gc-weak-nodes}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
sanitize=${MIKUSCAPE_LINUX_SANITIZE:+-fsanitize=$MIKUSCAPE_LINUX_SANITIZE}
font=userland/desktop/fonts/mahora/Mahora-Regular.ttf
name=browser-gc-weak-nodes-host-test
mkdir -p "$work"
[ -f "$library" ] || { echo "$name: FAIL (no $library)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

# The objects and libraries of the library's own link.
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
    tests/browser-gc-weak-nodes-host-test.c $objects $libraries -o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
failed=0
timeout 300 "$work/test" "$font" || failed=1
VM_GC_MOVE=64 VM_GC_BODIES=1 timeout 300 "$work/test" "$font" || failed=1
if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
