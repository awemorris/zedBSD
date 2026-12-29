#!/bin/sh
# Mutation check of tests/cloud-parts-host-test.c.
#
#   sh tests/cloud-parts-host-test-mutations.sh [WORKDIR]
#
# Each mutation introduces one defect in hash.c, names.c, or ranges.c;
# the test must FAIL for each mutation.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/cloud-parts-mut}
CC=${CC:-cc}
survived=0
n=0

mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir/userland/desktop/cloudsync" "$dir/userland/desktop/libonline" "$dir/userland/desktop/mediastorage" "$dir/tests"
	cp "$ROOT/userland/desktop/cloudsync/"*.h "$ROOT/userland/desktop/cloudsync/"*.c "$dir/userland/desktop/cloudsync/"
	cp "$ROOT/userland/desktop/libonline/json.h" "$ROOT/userland/desktop/libonline/json.c" "$dir/userland/desktop/libonline/"
	cp "$ROOT/userland/desktop/mediastorage/json.h" "$ROOT/userland/desktop/mediastorage/json.c" "$dir/userland/desktop/mediastorage/"
	cp "$ROOT/tests/cloud-parts-host-test.c" "$dir/tests/"
	target=$dir/userland/desktop/cloudsync/$file
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/userland/desktop/cloudsync/$file" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! "$CC" -std=c11 -D_DEFAULT_SOURCE -O2 -Wall -Wextra -I"$dir" \
	    "$dir/tests/cloud-parts-host-test.c" \
	    "$dir/userland/desktop/cloudsync/hash.c" \
	    "$dir/userland/desktop/cloudsync/names.c" \
	    "$dir/userland/desktop/cloudsync/ranges.c" \
	    "$dir/userland/desktop/cloudsync/item.c" \
	    "$dir/userland/desktop/libonline/json.c" \
	    "$dir/userland/desktop/mediastorage/json.c" \
	    -o "$dir/test" >"$dir/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$dir/test" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# M1: treat the last QuickXorHash cell as 64 bits instead of 32 bits.
mutate M1 hash.c 's/#define QUICKXOR_LAST_BITS\t32U/#define QUICKXOR_LAST_BITS\t64U/'
# M2: skip XORing the byte length into the end of the QuickXorHash digest.
mutate M2 hash.c 's/total = hash->length;/total = 0ULL;/'
# M3: cut strings by raw byte limit instead of UTF-8 character boundaries.
mutate M3 names.c 's/pos \+= step;/return max_bytes < len ? max_bytes : len;/'
# M4: bridge all gaps when overflowing 256 ranges in cl_ranges_store.
mutate M4 ranges.c 's/emit_count = RANGES_STORE_MAX;/emit_count = 1U; ranges->list[picks[0].index].last = ranges->list[ranges->count - 1U].last;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
