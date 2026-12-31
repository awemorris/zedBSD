#!/bin/sh
# Links tests/browser-gc-covers-host-test.c against the Linux host libbrowser
# objects using tests/browser-host-heap.sh, checks that a mismatched
# VM_HEAP_NEW define is rejected at compile time, and runs the C checks.
# Last line: browser-gc-covers-host-test: PASS or FAIL.
#   sh tests/browser-gc-covers-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-gc-covers}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
sanitize=${MIKUSCAPE_LINUX_SANITIZE:+-fsanitize=$MIKUSCAPE_LINUX_SANITIZE}
name=browser-gc-covers-host-test
mkdir -p "$out"
[ -f "$library" ] || { echo "$name: FAIL (no $library)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

# Verify compile fails when VM_HEAP_NEW disagrees with the build's stamp.
if [ -n "$heap_flags" ]; then
	wrong_flag=""
else
	wrong_flag="-DVM_HEAP_NEW=1"
fi
if ${CC:-cc} -std=gnu17 -D_GNU_SOURCE -c $wrong_flag \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
    tests/browser-gc-covers-host-test.c -o "$out/mismatch.o" >"$out/mismatch.log" 2>&1; then
	echo "FAIL heap_stamp: mismatched VM_HEAP_NEW compiled unexpectedly"
	echo "$name: FAIL"
	exit 1
fi
echo "PASS heap_stamp: mismatched VM_HEAP_NEW rejected at compile time"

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
    tests/browser-gc-covers-host-test.c $objects $libraries -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 120 "$out/test"
