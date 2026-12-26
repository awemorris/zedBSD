#!/bin/sh
# Builds and runs tests/usync-short-host-test.c, then checks that it fails
# for each of a few mistakes made in a copy of src/kern/proc/usync.c.
#
#   sh tests/usync-short-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/usync-short.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
SOURCE=$ROOT/src/kern/proc/usync.c
failed=0

# build NAME SOURCE: builds the test with one copy of the source.
build() {
	"$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
	    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
	    "$2" "$ROOT/tests/usync-short-host-test.c" \
	    -o "$WORK/$1" >"$WORK/$1.build.log" 2>&1
}

# mutate NAME OLD NEW: the test must fail with OLD, found once, made NEW.
mutate() {
	/usr/bin/python3 -I - "$SOURCE" "$WORK/$1.c" "$2" "$3" <<'PYEOF' || { echo "$1: NOT APPLIED"; failed=1; return; }
import sys
text = open(sys.argv[1]).read()
if text.count(sys.argv[3]) != 1:
    sys.exit(1)
open(sys.argv[2], "w").write(text.replace(sys.argv[3], sys.argv[4]))
PYEOF
	if ! build "$1" "$WORK/$1.c"; then
		echo "$1: DID NOT BUILD"
		failed=1
	elif timeout 60 "$WORK/$1" >"$WORK/$1.log" 2>&1; then
		echo "$1: SURVIVED"
		failed=1
	else
		echo "$1: KILLED"
	fi
}

if ! build test "$SOURCE"; then
	echo "BUILD FAILED (see $WORK/test.build.log)"
	exit 1
fi
timeout 60 "$WORK/test" || exit 1

mutate enomem 'if (error == ENOMEM)' 'if (error == ENOMEM && deadline == 1U)'
mutate every-error 'if (error == ENOMEM)' 'if (error != 0)'
mutate no-deadline 'if (deadline != 0 && deadline <= until) {' 'if (deadline == 1U) {'
mutate early-deadline 'deadline <= until' 'deadline < until'
mutate long-pause 'if (deadline != 0 && deadline <= until) {' 'if (deadline != 0) {'
mutate time-out 'if (error == ETIMEDOUT && shortened)' 'if (error == ETIMEDOUT && !shortened)'
mutate no-signal 'if (error == ETIMEDOUT && shortened)' 'if (error == EINTR || shortened)'
mutate wake '	/* A wake means: look again. */
	if (error == 0)
		return EAGAIN;' '	/* A wake means: look again. */
	if (error == 0)
		return 0;'
mutate missed-wake 'error = usync_pause_bucket(bucket, sequence, deadline, cancelable);' 'error = usync_pause_bucket(bucket, waitq_sequence(&bucket->waiters), deadline, cancelable);'
mutate no-cancel '	flags = WAITQ_INTERRUPTIBLE;
	if (cancelable)
		flags |= WAITQ_CANCELABLE;
	irq = spin_lock_irqsave(&bucket->lock);

	error = waitq_sleep(&bucket->waiters, &bucket->lock, sequence, until' '	flags = WAITQ_INTERRUPTIBLE;
	(void)cancelable;
	irq = spin_lock_irqsave(&bucket->lock);

	error = waitq_sleep(&bucket->waiters, &bucket->lock, sequence, until'

[ "$failed" -eq 0 ] || exit 1
