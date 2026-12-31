#!/bin/sh
# Tests storage/indexed-key.[ch] and storage/indexed-value.[ch]:
#   1. Standalone binary (linking only indexed-key.c, indexed-value.c, and base/)
#      built with ASan + UBSan and zero warnings: key ordering, round-trip,
#      separator, frozen golden sample, corrupted/fuzz inputs, key paths, and
#      the nesting ceiling.
#   2. Standalone custom-allocator binary (--wrap=malloc/calloc/realloc/free):
#      memory ceiling (64 * input + 64 KiB) on all corrupted/fuzz inputs and
#      exhaustive N-th allocation OOM injection with zero leaks.
#   3. Real libbrowser engine binary (linked with libbrowser objects):
#      end-to-end bind_remote_write -> value bytes -> wb_idb_value_open ->
#      bind_remote_deliver across many values, golden sample delivery, every
#      surviving 1-bit flip through bind_remote_read, real-JS key paths, the
#      nesting ceiling and the agreement of arrays with structuredClone.
# Last line: browser-indexed-value-host-test: PASS or FAIL.
#   sh tests/browser-indexed-value-host-test.sh [OUT_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
out=${1:-${TMPDIR:-$root/build/tmp}/browser-indexed-value}
build=${BUILD:-$root/build/browser-linux}
cc=${CC:-gcc}
sanitize=${MIKUSCAPE_LINUX_SANITIZE:-}
sanitize_flags=
if [ -n "$sanitize" ]; then
	sanitize_flags="-fsanitize=$sanitize -fno-omit-frame-pointer"
fi
mkdir -p "$out" || exit 1
name=browser-indexed-value-host-test
golden=$root/tests/data/browser-indexed-value-1.hex
keys=$root/tests/data/browser-indexed-key-1.hex
flips=$out/passing-flips.bin

base_srcs="userland/desktop/libbrowser/storage/indexed-key.c \
	userland/desktop/libbrowser/storage/indexed-value.c \
	userland/desktop/libbrowser/base/buffer.c \
	userland/desktop/libbrowser/base/vector.c \
	userland/desktop/libbrowser/base/utf.c"

# 1. Standalone build with ASan + UBSan (proves no bind/view/vm/js headers).
# shellcheck disable=SC2086
"$cc" -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
	-I. -Iuserland/desktop/libbrowser \
	tests/browser-indexed-value-host-test.c $base_srcs \
	-o "$out/standalone-asan" >"$out/standalone-asan-build.log" 2>&1 || {
	cat "$out/standalone-asan-build.log"
	echo "$name: FAIL (standalone ASan build)"
	exit 1
}

echo "== Part 1: standalone (ASan + UBSan)"
timeout 180 "$out/standalone-asan" "$golden" "$flips" "$keys" >"$out/standalone-asan.log" 2>&1
rc=$?
cat "$out/standalone-asan.log"
if [ "$rc" -ne 0 ] || [ "$(tail -n 1 "$out/standalone-asan.log")" != "PASS" ]; then
	echo "$name: FAIL (standalone ASan run, rc=$rc)"
	exit 1
fi

# 2. Standalone build with wrapped allocator for memory-cap and OOM checks.
# shellcheck disable=SC2086
"$cc" -std=c11 -O2 -g -Wall -Wextra -Werror -DINDEXED_TEST_ALLOC_HOOK \
	-I. -Iuserland/desktop/libbrowser \
	tests/browser-indexed-value-host-test.c $base_srcs \
	-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free \
	-o "$out/standalone-alloc" >"$out/standalone-alloc-build.log" 2>&1 || {
	cat "$out/standalone-alloc-build.log"
	echo "$name: FAIL (standalone alloc-hook build)"
	exit 1
}

echo "== Part 2: standalone allocator cap & exhaustive OOM"
timeout 180 "$out/standalone-alloc" "$golden" >"$out/standalone-alloc.log" 2>&1
rc=$?
cat "$out/standalone-alloc.log"
if [ "$rc" -ne 0 ] || [ "$(tail -n 1 "$out/standalone-alloc.log")" != "PASS" ]; then
	echo "$name: FAIL (standalone alloc-hook run, rc=$rc)"
	exit 1
fi

# 3. Real libbrowser engine integration (bind_remote_write / bind_remote_deliver / bind_remote_read).
library=$build/lib/libbrowser.so
if [ ! -f "$library" ]; then
	ZEDBSD_DIRECT_PYTHON=1 TMPDIR="$root/build/tmp" make -f apps/browser/linux/Makefile -j4 \
		CC="$cc" MIKUSCAPE_LINUX_BUILD="$build" MIKUSCAPE_LINUX_SANITIZE="$sanitize" \
		browser >"$out/engine-make.log" 2>&1 || {
		tail -n 40 "$out/engine-make.log"
		echo "$name: FAIL (libbrowser build)"
		exit 1
	}
fi

link=$(make -s -f apps/browser/linux/Makefile -n -W "$build/obj/userland/desktop/libbrowser/storage/indexed-value.o" \
	CC="$cc" MIKUSCAPE_LINUX_BUILD="$build" MIKUSCAPE_LINUX_SANITIZE="$sanitize" "$library" 2>/dev/null | grep -- '-soname,libbrowser.so ')
[ -n "$link" ] || { echo "$name: FAIL (no link command for $library)"; exit 1; }
objects=
libraries=
for word in $link; do
	case $word in
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

# The test is compiled for the heap the engine was built with.
. "$root/tests/browser-host-heap.sh"
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

# shellcheck disable=SC2086
"$cc" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $sanitize_flags $heap_flags -DINDEXED_TEST_REAL_ENGINE \
	-I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
	tests/browser-indexed-value-host-test.c userland/tests/browser-threads/threads-posix.c \
	$objects $libraries -Wl,-rpath,"$build/lib" -o "$out/real-engine" >"$out/real-engine-build.log" 2>&1 || {
	cat "$out/real-engine-build.log"
	echo "$name: FAIL (real engine build)"
	exit 1
}

echo "== Part 3: real bind/remote.c writer & reader integration"
timeout 180 "$out/real-engine" "$golden" "$flips" >"$out/real-engine.log" 2>&1
rc=$?
cat "$out/real-engine.log"
if [ "$rc" -ne 0 ] || [ "$(tail -n 1 "$out/real-engine.log")" != "PASS" ]; then
	echo "$name: FAIL (real engine run, rc=$rc)"
	exit 1
fi

echo "$name: PASS"
exit 0
