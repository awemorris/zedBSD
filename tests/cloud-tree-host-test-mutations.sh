#!/bin/sh
# Mutation check of tests/cloud-tree-host-test.c.
#
#   sh tests/cloud-tree-host-test-mutations.sh [WORKDIR]
#
# Each mutation introduces one defect in tree.c or order.c;
# the test must FAIL for each mutation.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/cloud-tree-mut}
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
	cp "$ROOT/tests/cloud-tree-host-test.c" "$dir/tests/"
	target=$dir/userland/desktop/cloudsync/$file
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/userland/desktop/cloudsync/$file" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! "$CC" -std=c11 -D_DEFAULT_SOURCE -O2 -Wall -Wextra -DCL_ARENA_TEST_HOOKS -DCL_TREE_TEST_HOOKS -I"$dir" \
	    "$dir/tests/cloud-tree-host-test.c" \
	    "$dir/userland/desktop/cloudsync/tree.c" \
	    "$dir/userland/desktop/cloudsync/arena.c" \
	    "$dir/userland/desktop/cloudsync/order.c" \
	    "$dir/userland/desktop/cloudsync/names.c" \
	    "$dir/userland/desktop/cloudsync/item.c" \
	    "$dir/userland/desktop/cloudsync/ranges.c" \
	    "$dir/userland/desktop/libonline/json.c" \
	    "$dir/userland/desktop/mediastorage/json.c" \
	    -o "$dir/test" >"$dir/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 120 "$dir/test" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# M1: omit target_name_map candidates in order_find_slot_wait (holder only).
mutate M1 order.c 's/slot = order_name_map_find\(order->target_name_map,/slot = NULL; if (0) slot = order_name_map_find(order->target_name_map,/'
# M2: ignore Rule 2 orphan promotion to root in tree_recompute_placement.
mutate M2 tree.c 's/else if \(hit_removed == 0 && obj->has_local_content != 0\)/else if (0 \&\& hit_removed == 0 \&\& obj->has_local_content != 0)/'
# M3: wait forever on held=2 blockers in order_find_slot_wait.
mutate M3 order.c 's/last_vacate->change\.held != 2U/1/'
# M4: drop early check on unstuck join.
mutate M4 order.c 's/if \(stuck == 0 && later->early == 0\)/if (0 \&\& stuck == 0 \&\& later->early == 0)/'
# M5: discard sent history when joining into CL_REMOVE.
mutate M5 order.c 's/memcpy\(earlier->sent, sent_stage\.sent, sizeof\(earlier->sent\)\);/if (next_op != CL_REMOVE) memcpy(earlier->sent, sent_stage.sent, sizeof(earlier->sent)); else sent_stage.sent_count = 0U;/'
# M6: leave the next of a name chain pointing back at the object taken out.
mutate M6 tree.c 's/other->name_prev = child->name_prev;/(void)other;/'
# M7: keep the hash of the old identifier on an object that is given a new one.
mutate M7 tree.c 's/\n\t\tobj_from->object_hash = \(uint32_t\)tree_hash_str\(final_to\);//'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
