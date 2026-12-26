#!/bin/sh
# Builds and runs tests/semaphore-host-test.c against src/libc/semaphore.c.
#
#   sh tests/semaphore-host-test.sh [SRC [WORKDIR [--bench|--no-asan]]]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/src/libc/semaphore.c}
WORK=${2:-$ROOT/build/tmp/semaphore}
MODE=${3:-}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)

# Extracts SEM_* macro definitions and _Static_assert lines from SRC.
grep -E '^#define[[:space:]]+SEM_|^_Static_assert\(' "$SRC" > "$WORK/sem-defines.inc" || true

# Cuts function NAME (the line before NAME( is its return type) out of SRC.
cut_fn() {
	awk -v name="$1" '
		$0 == name "(" { print prev; on = 1 }
		on { print }
		on && /^}$/ { exit }
		{ prev = $0 }' "$SRC" > "$WORK/$1.inc"
	test -s "$WORK/$1.inc" || { echo "cut_fn: $1 not found"; exit 2; }
}

for f in sem_init sem_destroy sem_trywait sem_wait sem_timedwait sem_clockwait \
	sem_post sem_getvalue sem_wait_common cancel_point sem_usync_wait \
	cancelable_flag sem_usync_wake; do
	cut_fn "$f"
done

LOCK_FLAGS=""
if grep -q '^sem_lock($' "$SRC"; then
	cut_fn sem_lock
	cut_fn sem_unlock
	LOCK_FLAGS="-DSEM_LOCK_BODY=\"$WORK/sem_lock.inc\" -DSEM_UNLOCK_BODY=\"$WORK/sem_unlock.inc\""
fi

SAN_FLAGS="-fsanitize=address,undefined"
OPT_FLAGS="-O1 -g"
RUN_ARGS=""
if [ "$MODE" = "--bench" ]; then
	SAN_FLAGS=""
	OPT_FLAGS="-O2"
	RUN_ARGS="--bench"
elif [ "$MODE" = "--no-asan" ]; then
	SAN_FLAGS=""
fi

# shellcheck disable=SC2086
cc -Wall -Wextra -Werror -Wno-address $OPT_FLAGS $SAN_FLAGS -pthread \
	-DSEM_DEFINES_BODY="\"$WORK/sem-defines.inc\"" \
	-DSEM_INIT_BODY="\"$WORK/sem_init.inc\"" \
	-DSEM_DESTROY_BODY="\"$WORK/sem_destroy.inc\"" \
	-DSEM_TRYWAIT_BODY="\"$WORK/sem_trywait.inc\"" \
	-DSEM_WAIT_BODY="\"$WORK/sem_wait.inc\"" \
	-DSEM_TIMEDWAIT_BODY="\"$WORK/sem_timedwait.inc\"" \
	-DSEM_CLOCKWAIT_BODY="\"$WORK/sem_clockwait.inc\"" \
	-DSEM_POST_BODY="\"$WORK/sem_post.inc\"" \
	-DSEM_GETVALUE_BODY="\"$WORK/sem_getvalue.inc\"" \
	-DSEM_WAIT_COMMON_BODY="\"$WORK/sem_wait_common.inc\"" \
	-DSEM_CANCEL_POINT_BODY="\"$WORK/cancel_point.inc\"" \
	-DSEM_USYNC_WAIT_BODY="\"$WORK/sem_usync_wait.inc\"" \
	-DSEM_CANCELABLE_FLAG_BODY="\"$WORK/cancelable_flag.inc\"" \
	-DSEM_USYNC_WAKE_BODY="\"$WORK/sem_usync_wake.inc\"" \
	$LOCK_FLAGS \
	"$ROOT/tests/semaphore-host-test.c" -o "$WORK/semaphore-host-test"

timeout 15 "$WORK/semaphore-host-test" $RUN_ARGS
