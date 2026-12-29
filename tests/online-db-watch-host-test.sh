#!/bin/sh
# Builds and runs tests/online-db-watch-host-test.c against
# userland/desktop/libonline/db.c with ASan+UBSan (production, fault-hook,
# and allocator-wrap builds) and with TSan for concurrent watch tests.
#
#   sh tests/online-db-watch-host-test.sh OUTDIR
#
# The last line is "online-db-watch: PASS" or "online-db-watch: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd -P)
CC=${CC:-cc}

BASE_FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror"
ASAN_FLAGS="$BASE_FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all"
TSAN_FLAGS="$BASE_FLAGS -fsanitize=thread -fno-sanitize-recover=all"

# Production build under ASan+UBSan for D1, D3, D4, D6, D7, D8.
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -I"$ROOT" \
	"$ROOT/tests/online-db-watch-host-test.c" \
	"$ROOT/userland/desktop/libonline/db.c" \
	-o "$OUT/online-db-watch-asan" -pthread

# Test-hook build under ASan+UBSan for D2 (pwrite/fsync failure and compaction).
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -DOL_DB_TEST_HOOKS -I"$ROOT" \
	"$ROOT/tests/online-db-watch-host-test.c" \
	"$ROOT/userland/desktop/libonline/db.c" \
	-o "$OUT/online-db-watch-hooks" -pthread

# Allocator-wrap build under ASan+UBSan for D5 (watch OOM -> commit 0, all=1, no leaks).
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -DOL_DB_WRAP_ALLOC -I"$ROOT" \
	"$ROOT/tests/online-db-watch-host-test.c" \
	"$ROOT/userland/desktop/libonline/db.c" \
	-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc \
	-o "$OUT/online-db-watch-oom" -pthread

# Production build under TSan for concurrent D3, D6, D7.
# shellcheck disable=SC2086
"$CC" $TSAN_FLAGS -I"$ROOT" \
	"$ROOT/tests/online-db-watch-host-test.c" \
	"$ROOT/userland/desktop/libonline/db.c" \
	-o "$OUT/online-db-watch-tsan" -pthread

RUN=$(mktemp -d "$OUT/run.XXXXXX")
failed=0

run_case() {
	bin=$1
	tag=$2
	name=$3
	mkdir -p "$RUN/$tag"
	if ! timeout 60 "$bin" "$name" "$RUN/$tag"; then
		echo "$tag: failed"
		failed=$((failed + 1))
	fi
}

run_case "$OUT/online-db-watch-asan"  d1_basic  d1
run_case "$OUT/online-db-watch-hooks" d2_faults d2
run_case "$OUT/online-db-watch-asan"  d3_atomic d3
run_case "$OUT/online-db-watch-asan"  d4_limits d4
run_case "$OUT/online-db-watch-oom"   d5_oom    d5
run_case "$OUT/online-db-watch-asan"  d6_wait   d6
run_case "$OUT/online-db-watch-asan"  d7_stress d7
run_case "$OUT/online-db-watch-asan"  d8_multi  d8
run_case "$OUT/online-db-watch-tsan"  tsan_d3   d3
run_case "$OUT/online-db-watch-tsan"  tsan_d6   d6
run_case "$OUT/online-db-watch-tsan"  tsan_d7   d7

if [ "$failed" -ne 0 ]; then
	echo "online-db-watch: FAIL ($failed)"
	exit 1
fi
echo "online-db-watch: PASS"
