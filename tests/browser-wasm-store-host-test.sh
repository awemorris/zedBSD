#!/bin/sh
# Checks what WebAssembly's instances keep and share (libbrowser/wasm/memory.c,
# table.c, tag.c and types.c): memories, tables, globals, tags and exceptions
# and the numbers of function types, linked against the Linux host libbrowser
# objects, with the four files built again so that each of their requests for memory can be failed.
# It runs once as it is and once with the collector's tests of moving and of
# freeing bodies on.
# Last line: browser-wasm-store-host-test: PASS or FAIL.
#   sh tests/browser-wasm-store-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-wasm-store}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
directory=userland/desktop/libbrowser
name=browser-wasm-store-host-test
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
	*/wasm/memory.o|*/wasm/table.o|*/wasm/tag.o|*/wasm/types.o) ;;
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

flags="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags"
includes="-I. -Iapps/keiland/include -I$build/include -I$directory"

# The three files are compiled with the test's allocator and address space, so that each request can be made to fail.
cat >"$out/wrap.h" <<'WRAP'
#include <stddef.h>
#include <stdlib.h>
#include "base/os-system.h"
void *wasm_test_malloc(size_t size);
void *wasm_test_calloc(size_t count, size_t size);
void *wasm_test_realloc(void *pointer, size_t size);
void wasm_test_free(void *pointer);
int wasm_test_reserve(size_t size, void **memory);
int wasm_test_commit(void *memory, size_t offset, size_t size);
void wasm_test_release(void *memory, size_t size);
#define malloc(sz) wasm_test_malloc(sz)
#define calloc(n, sz) wasm_test_calloc((n), (sz))
#define realloc(p, sz) wasm_test_realloc((p), (sz))
#define free(p) wasm_test_free(p)
#define wb_os_reserve wasm_test_reserve
#define wb_os_commit wasm_test_commit
#define wb_os_release wasm_test_release
WRAP
for source in memory table tag types; do
	# shellcheck disable=SC2086
	${CC:-cc} $flags $includes -include "$out/wrap.h" -c "$directory/wasm/$source.c" -o "$out/$source.o" || {
		echo "$name: FAIL (build $source.c)"
		exit 1
	}
	objects="$objects $out/$source.o"
done

# shellcheck disable=SC2086
${CC:-cc} $flags $includes tests/browser-wasm-store-host-test.c userland/tests/browser-threads/threads-posix.c \
    $objects $libraries -lpthread -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 600 "$out/test" || { echo "$name: FAIL"; exit 1; }
VM_GC_MOVE=64 VM_GC_BODIES=1 timeout 900 "$out/test" || { echo "$name: FAIL (moving and freeing)"; exit 1; }
echo "$name: PASS"
