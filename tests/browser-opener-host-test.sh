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
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc_plain=${CC:-clang}
cc_san=${SAN_CC:-gcc}
sources="userland/desktop/libbrowser/view/opener.c userland/desktop/libbrowser/base/vector.c userland/desktop/libbrowser/base/thread.c userland/tests/browser-threads/threads-posix.c"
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
    tests/browser-opener-host-test.c userland/desktop/libbrowser/base/vector.c \
    userland/desktop/libbrowser/base/thread.c userland/tests/browser-threads/threads-posix.c \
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
    -c userland/tests/browser-threads/threads-posix.c -o "$work/threads-posix-alloc.o" &&
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer -DOPENER_TEST_ALLOC $includes \
    -c tests/browser-opener-host-test.c -o "$work/test-alloc.o" &&
"$cc_san" $cflags -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$work/test-alloc.o" "$work/opener-alloc.o" "$work/vector-alloc.o" \
    "$work/thread-alloc.o" "$work/threads-posix-alloc.o" -lpthread -o "$work/alloc-asan" || {
	echo "FAIL build-alloc-asan"
	exit 1
}
run_bin alloc-asan "$work/alloc-asan" "ASAN_OPTIONS=detect_leaks=1"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
