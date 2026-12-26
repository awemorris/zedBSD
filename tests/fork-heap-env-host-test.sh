#!/bin/sh
# Builds and runs tests/fork-heap-env-host-test.c against src/libc/pthread.c
# and src/libc/heap.c.
#
#   sh tests/fork-heap-env-host-test.sh [SRC [WORKDIR [--bench|--fast]]]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/src/libc/pthread.c}
mkdir -p "$ROOT/build/tmp"
WORK=${2:-$(mktemp -d "$ROOT/build/tmp/fork-heap-env.XXXXXX")}
MODE=${3:-}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)

# Cuts function NAME (the line before NAME( is its return type) out of SRC.
cut_fn() {
	awk -v name="$1" '
		$0 == name "(" { print prev; on = 1 }
		on { print }
		on && /^}$/ { exit }
		{ prev = $0 }' "$SRC" > "$WORK/$1.inc"
	test -s "$WORK/$1.inc" || { echo "cut_fn: $1 not found"; exit 2; }
}

for f in __pthread_fork_prepare __pthread_fork_parent __pthread_fork_child; do
	cut_fn "$f"
done

cc -Wall -Wextra -Werror -O2 -g -pthread -I"$ROOT" \
	-Dmalloc=zb_unused_malloc \
	-Dcalloc=zb_unused_calloc \
	-Drealloc=zb_unused_realloc \
	-Dfree=zb_unused_free \
	-c "$ROOT/src/libc/heap.c" -o "$WORK/heap.o"

cc -Wall -Wextra -Werror -Wno-address -O2 -g -pthread -I"$ROOT" \
	-DFORK_PREPARE_BODY="\"$WORK/__pthread_fork_prepare.inc\"" \
	-DFORK_PARENT_BODY="\"$WORK/__pthread_fork_parent.inc\"" \
	-DFORK_CHILD_BODY="\"$WORK/__pthread_fork_child.inc\"" \
	"$ROOT/tests/fork-heap-env-host-test.c" \
	"$WORK/heap.o" \
	-o "$WORK/fork-heap-env-host-test"

timeout 120 "$WORK/fork-heap-env-host-test" $MODE
