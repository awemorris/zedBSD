#!/bin/sh
# Builds and runs tests/pthread-spin-host-test.c against src/libc/pthread.c.
#
#   sh tests/pthread-spin-host-test.sh [SRC [WORKDIR]]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/src/libc/pthread.c}
WORK=${2:-$ROOT/build/tmp/pthread-spin}
mkdir -p "$WORK"

# Extracts SPIN_* macro definitions if present in SRC.
grep -E '^#define[[:space:]]+SPIN_' "$SRC" > "$WORK/spin-defines.inc" || true

# Cuts function NAME (the line before NAME( is its return type) out of SRC.
cut_fn() {
	awk -v name="$1" '
		$0 == name "(" { print prev; on = 1 }
		on { print }
		on && /^}$/ { exit }
		{ prev = $0 }' "$SRC" > "$WORK/$1.inc"
	test -s "$WORK/$1.inc" || { echo "cut_fn: $1 not found"; exit 2; }
}

for f in pthread_spin_init pthread_spin_destroy pthread_spin_trylock \
	pthread_spin_lock pthread_spin_unlock; do
	cut_fn "$f"
done

cc -Wall -Wextra -Werror -O1 -g -pthread \
	-DSPIN_DEFINES_BODY="\"$WORK/spin-defines.inc\"" \
	-DSPIN_INIT_BODY="\"$WORK/pthread_spin_init.inc\"" \
	-DSPIN_DESTROY_BODY="\"$WORK/pthread_spin_destroy.inc\"" \
	-DSPIN_TRYLOCK_BODY="\"$WORK/pthread_spin_trylock.inc\"" \
	-DSPIN_LOCK_BODY="\"$WORK/pthread_spin_lock.inc\"" \
	-DSPIN_UNLOCK_BODY="\"$WORK/pthread_spin_unlock.inc\"" \
	"$ROOT/tests/pthread-spin-host-test.c" -o "$WORK/pthread-spin-host-test"

timeout 30 "$WORK/pthread-spin-host-test"
