#!/bin/sh
# Builds and runs tests/online-db-host-test.c against userland/desktop/libonline/db.c
# with ASan+UBSan (production build and fault/kill test-hook build) and with TSan
# for the 4-thread concurrency scenario.
#
#   sh tests/online-db-host-test.sh OUTDIR
#
# The last line is "online-db: PASS" or "online-db: FAIL (number)".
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

# Production build under ASan+UBSan (no test hooks).
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -I"$ROOT" \
	"$ROOT/tests/online-db-host-test.c" \
	"$ROOT/userland/desktop/libonline/db.c" \
	-o "$OUT/online-db-asan" -pthread

# Test-hook build under ASan+UBSan for compaction SIGKILL and ENOSPC/EIO injection,
# and for the key packs the churn scenario counts and refuses.
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -DOL_DB_TEST_HOOKS -DOL_DB_TEST_PACK_HOOK -I"$ROOT" \
	"$ROOT/tests/online-db-host-test.c" \
	"$ROOT/userland/desktop/libonline/db.c" \
	-o "$OUT/online-db-hooks" -pthread

# Small-limit build under ASan+UBSan for N9 (exact OL_DB_FILE_MAX and over-limit compaction).
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -DOL_DB_FILE_MAX=1843330ULL -I"$ROOT" \
	"$ROOT/tests/online-db-host-test.c" \
	"$ROOT/userland/desktop/libonline/db.c" \
	-o "$OUT/online-db-smallmax" -pthread

# Allocator-wrap build under ASan+UBSan for M (every malloc/calloc/realloc/strdup failure).
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -DOL_DB_TEST_HOOKS -DOL_DB_WRAP_ALLOC \
	-DDB_COMPACT_MIN_SIZE=32768U -DDB_COMPACT_FRAME_TARGET=8192U -I"$ROOT" \
	"$ROOT/tests/online-db-host-test.c" \
	"$ROOT/userland/desktop/libonline/db.c" \
	-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=strdup \
	-o "$OUT/online-db-oom" -pthread

# Production build under TSan for 4-thread concurrency verification.
# shellcheck disable=SC2086
"$CC" $TSAN_FLAGS -I"$ROOT" \
	"$ROOT/tests/online-db-host-test.c" \
	"$ROOT/userland/desktop/libonline/db.c" \
	-o "$OUT/online-db-tsan" -pthread

RUN=$(mktemp -d "$OUT/run.XXXXXX")
failed=0

run_case() {
	bin=$1
	tag=$2
	name=$3
	shift 3
	mkdir -p "$RUN/$tag"
	if ! timeout 60 "$bin" "$name" "$RUN/$tag" "$@"; then
		echo "$tag: failed"
		failed=$((failed + 1))
	fi
}

run_case "$OUT/online-db-asan"     basic          basic
run_case "$OUT/online-db-asan"     limit1m        limit1m
run_case "$OUT/online-db-asan"     trunc_a        trunc 0 1100
run_case "$OUT/online-db-asan"     trunc_b        trunc 1101 2200
run_case "$OUT/online-db-asan"     trunc_c        trunc 2201 3300
run_case "$OUT/online-db-asan"     trunc_d        trunc 3301 4400
run_case "$OUT/online-db-asan"     trunc_e        trunc 4401 5500
run_case "$OUT/online-db-asan"     trunc_f        trunc 5501 99999
run_case "$OUT/online-db-asan"     flip           flip
run_case "$OUT/online-db-asan"     blocks         blocks
run_case "$OUT/online-db-asan"     foreign_header foreign_header
run_case "$OUT/online-db-asan"     version        version
run_case "$OUT/online-db-asan"     edge_fixes     edge_fixes
run_case "$OUT/online-db-smallmax" file_max       file_max
run_case "$OUT/online-db-oom"      oom            oom
run_case "$OUT/online-db-hooks"    compact_kill   compact_kill
run_case "$OUT/online-db-hooks"    faults         faults
run_case "$OUT/online-db-hooks"    churn          churn
run_case "$OUT/online-db-asan"     concurrent     concurrent
run_case "$OUT/online-db-tsan"     tsan           tsan
# Performance printout is informational and does not affect pass/fail.
mkdir -p "$RUN/perf"
timeout 60 "$OUT/online-db-asan" perf "$RUN/perf" || echo "perf: timed out or skipped"

if [ "$failed" -ne 0 ]; then
	echo "online-db: FAIL ($failed)"
	exit 1
fi
echo "online-db: PASS"
