#!/bin/sh
# Checks the top-level window opener registry (view/opener.c) linked alone
# against base/vector.c and base/thread.c: reservation and drop semantics,
# cross-group isolation, sender-leave delivery, document lifecycle state table,
# pending/queue/instance limits, single payload release outside the lock,
# deterministic allocation failure injection, internal CLOSING/group-filter
# behavior, and 8-thread concurrency under plain, ASan/UBSan, and TSan.
# Last line: browser-opener-host-test: PASS or FAIL.
#   sh tests/browser-opener-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-opener-host-test}
name=browser-opener-host-test
. ./tests/browser-host-heap.sh
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc_plain=${CC:-clang}
cc_san=${SAN_CC:-gcc}
sources="userland/desktop/libbrowser/view/opener.c userland/desktop/libbrowser/base/vector.c userland/desktop/libbrowser/base/buffer.c userland/desktop/libbrowser/base/utf.c userland/desktop/libbrowser/base/thread.c userland/tests/browser-threads/threads-posix.c"
includes="-I. -Iapps/keiland/include -Iuserland/desktop/libbrowser"
cflags="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror"
failed=0

run_bin() {
	label=$1
	bin=$2
	env_prefix=$3
	if [ -n "$env_prefix" ]; then
		eval "$env_prefix timeout 180 \"\$bin\"" >"$work/$label.out" 2>&1
	else
		timeout 180 "$bin" >"$work/$label.out" 2>&1
	fi
	rc=$?
	tail -n 3 "$work/$label.out"
	if [ "$rc" -ne 0 ]; then
		echo "FAIL $label (exit $rc, see $work/$label.out)"
		failed=1
	else
		echo "PASS $label"
	fi
}

# 1. Header independence check: view/opener.h compiles without view/bind/storage headers.
cat >"$work/header-check.c" <<'EOF'
#include "view/opener.h"
int header_check_dummy(void);
int header_check_dummy(void) { return 0; }
EOF
"$cc_plain" $cflags $includes -c "$work/header-check.c" -o "$work/header-check.o" || {
	echo "FAIL header-independence"
	failed=1
}

# 2. Plain registry unit + concurrency test (links opener.c alone).
"$cc_plain" $cflags $includes tests/browser-opener-host-test.c $sources -lpthread -o "$work/unit-plain" || {
	echo "FAIL build-unit-plain"
	exit 1
}
run_bin unit-plain "$work/unit-plain" ""

# 3. ASan + UBSan registry unit + concurrency test.
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer $includes \
    tests/browser-opener-host-test.c $sources -lpthread -o "$work/unit-asan" || {
	echo "FAIL build-unit-asan"
	exit 1
}
run_bin unit-asan "$work/unit-asan" "ASAN_OPTIONS=detect_leaks=1"

# 4. TSan registry unit + concurrency test.
"$cc_san" $cflags -fsanitize=thread -fno-omit-frame-pointer $includes \
    tests/browser-opener-host-test.c $sources -lpthread -o "$work/unit-tsan" || {
	echo "FAIL build-unit-tsan"
	exit 1
}
run_bin unit-tsan "$work/unit-tsan" ""

# 5. Internal state checks (CLOSING + group-mismatch filtering + row count == 0) under ASan.
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer -DOPENER_TEST_INTERNALS $includes \
    tests/browser-opener-host-test.c userland/desktop/libbrowser/base/vector.c userland/desktop/libbrowser/base/buffer.c \
    userland/desktop/libbrowser/base/utf.c userland/desktop/libbrowser/base/thread.c userland/tests/browser-threads/threads-posix.c \
    -lpthread -o "$work/internals-asan" || {
	echo "FAIL build-internals-asan"
	exit 1
}
run_bin internals-asan "$work/internals-asan" "ASAN_OPTIONS=detect_leaks=1"

# 6. Allocation failure injection test (every malloc/calloc/realloc site) under ASan.
cat >"$work/alloc-wrap.h" <<'EOF'
#include <stddef.h>
#include <stdlib.h>
void *opener_test_malloc(size_t size);
void *opener_test_calloc(size_t count, size_t size);
void *opener_test_realloc(void *pointer, size_t size);
#define malloc(sz) opener_test_malloc(sz)
#define calloc(n, sz) opener_test_calloc((n), (sz))
#define realloc(p, sz) opener_test_realloc((p), (sz))
EOF
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer $includes -include "$work/alloc-wrap.h" \
    -c userland/desktop/libbrowser/view/opener.c -o "$work/opener-alloc.o" &&
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer $includes -include "$work/alloc-wrap.h" \
    -c userland/desktop/libbrowser/base/vector.c -o "$work/vector-alloc.o" &&
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer $includes -include "$work/alloc-wrap.h" \
    -c userland/desktop/libbrowser/base/thread.c -o "$work/thread-alloc.o" &&
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer $includes -include "$work/alloc-wrap.h" \
    -c userland/desktop/libbrowser/base/buffer.c -o "$work/buffer-alloc.o" &&
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer $includes -include "$work/alloc-wrap.h" \
    -c userland/desktop/libbrowser/base/utf.c -o "$work/utf-alloc.o" &&
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer $includes -include "$work/alloc-wrap.h" \
    -c userland/tests/browser-threads/threads-posix.c -o "$work/threads-posix-alloc.o" &&
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer -DOPENER_TEST_ALLOC $includes \
    -c tests/browser-opener-host-test.c -o "$work/test-alloc.o" &&
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$work/test-alloc.o" "$work/opener-alloc.o" "$work/vector-alloc.o" \
    "$work/buffer-alloc.o" "$work/utf-alloc.o" "$work/thread-alloc.o" "$work/threads-posix-alloc.o" -lpthread -o "$work/alloc-asan" || {
	echo "FAIL build-alloc-asan"
	exit 1
}
run_bin alloc-asan "$work/alloc-asan" "ASAN_OPTIONS=detect_leaks=1"

# 7. Two-view 200-cycle lifecycle stress test (optional via VIEW_TEST=1, default 1).
run_view_variant() {
	variant=$1
	sanitize=$2
	build_dir=$3
	env_prefix=$4
	echo "== building engine for view-$variant ($sanitize)"
	ZEDBSD_DIRECT_PYTHON=1 TMPDIR="$root/build/tmp" \
	    make -f apps/browser/linux/Makefile -j4 CC="$cc_san" \
	    MIKUSCAPE_LINUX_BUILD="$build_dir" MIKUSCAPE_LINUX_SANITIZE="$sanitize" \
	    "$build_dir/lib/libbrowser.so" "$build_dir/libexec/keiland-pdf" >"$work/make-view-$variant.log" 2>&1 || {
		echo "FAIL build-engine-$variant (see $work/make-view-$variant.log)"
		failed=1
		return
	}
	# WebGL's and WebGPU's objects are left out: they need EGL or a GPU.  bind/webgl-none.c and webgpu-none.c answer what the others ask of them.
	objects=$(ZEDBSD_DIRECT_PYTHON=1 TMPDIR="$root/build/tmp" \
	    make -n -W userland/desktop/libbrowser/base/vector.c -f apps/browser/linux/Makefile \
	    CC="$cc_san" MIKUSCAPE_LINUX_BUILD="$build_dir" MIKUSCAPE_LINUX_SANITIZE="$sanitize" \
	    "$build_dir/lib/libbrowser.so" |
	    grep -- '-soname,libbrowser.so' | tr ' ' '\n' | grep '\.o$' | grep -vE '/webgl/|/bind/webg(l|pu)(-[a-z]+)?\.o$' | grep -v '/view/opener\.o$')
	if [ -z "$objects" ]; then
		echo "FAIL objects-$variant"
		failed=1
		return
	fi
	heap_flags=$(browser_host_heap_flags "$build_dir") || {
		echo "FAIL heap-$variant"
		failed=1
		return
	}
	# What the engine hands to the registry goes through the test, which counts it and its release.
	"$cc_san" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
	    -fsanitize="$sanitize" -fno-omit-frame-pointer -DOPENER_VIEW_TEST \
	    -Wl,--wrap=opener_post -Wl,--wrap=opener_send \
	    -I. -Iapps/keiland/include -I"$build_dir/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
	    tests/browser-opener-host-test.c userland/tests/browser-threads/threads-posix.c userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
	    -L"$build_dir/lib" -ltruetype -ljpeg -lpng -lz -lgif -lzed-egl -lzed-gles -l:libvulkan.so.1 \
	    -Wl,-rpath,"$root/$build_dir/lib" -Wl,-rpath-link,"$build_dir/lib" \
	    -lm -ldl -lpthread -o "$work/view-$variant" 2>"$work/link-view-$variant.log" || {
		echo "FAIL link-view-$variant (see $work/link-view-$variant.log)"
		failed=1
		return
	}
	if [ -n "$env_prefix" ]; then
		eval "$env_prefix timeout 600 \"\$work/view-\$variant\"" >"$work/view-$variant.out" 2>&1
	else
		timeout 600 "$work/view-$variant" >"$work/view-$variant.out" 2>&1
	fi
	rc=$?
	tail -n 12 "$work/view-$variant.out"
	if [ "$rc" -ne 0 ]; then
		echo "FAIL view-$variant (exit $rc, see $work/view-$variant.out)"
		failed=1
	else
		echo "PASS view-$variant"
	fi
}

if [ "${VIEW_TEST:-1}" -ne 0 ]; then
	run_view_variant asan "address,undefined" "build/browser-linux-asan" "ASAN_OPTIONS=detect_leaks=0"
	run_view_variant tsan "thread" "build/browser-linux-tsan" ""
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
