#!/bin/sh
# Mutation check of tests/file-async-thread-host-test.c.
#
#   sh tests/file-async-thread-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vfs/file-async.c; the
# test (built with the thread sanitizer) must FAIL for it.  Prints `Tn: KILLED`
# or `Tn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived, did not apply or did not build.  The unmutated source must pass
# first.  The tree's source is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/file-async-thread-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
SRC=$ROOT/src/kern/vfs/file-async.c
survived=0
n=0

# build_test SOURCE OUTDIR: builds the test against the given file-async.c.
build_test() {
	cc -std=c99 -O1 -Wall -Wextra -Werror -I"$ROOT/include" -I"$ROOT/src" -pthread \
	    -fsanitize=thread \
	    -DFILE_ASYNC_TEST_SOURCE="\"$1\"" \
	    "$ROOT/tests/file-async-thread-host-test.c" -o "$2/test" >"$2/build.log" 2>&1
}

# mutate ID OLD NEW [OLD2 NEW2]: replaces the first OLD (an exact string) with
# NEW, and then OLD2 with NEW2, in a copy and runs the test on it.  The test
# runs up to three times: a race is found by luck, a failed check is not.
mutate() {
	id=$1
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	if ! SRC=$SRC OUT=$WORK/$id/file-async.c OLD=$2 NEW=$3 OLD2=${4-} NEW2=${5-} /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if os.environ["OLD"] not in s:
    raise SystemExit(1)
s = s.replace(os.environ["OLD"], os.environ["NEW"], 1)
if os.environ["OLD2"]:
    if os.environ["OLD2"] not in s:
        raise SystemExit(1)
    s = s.replace(os.environ["OLD2"], os.environ["NEW2"], 1)
open(os.environ["OUT"], "w").write(s)
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if ! build_test "$WORK/$id/file-async.c" "$WORK/$id"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	for run in 1 2 3; do
		if ! timeout 120 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
			echo "$id: KILLED"
			return
		fi
	done
	echo "$id: SURVIVED"
	survived=$((survived + 1))
}

mkdir -p "$WORK/base"
build_test "$SRC" "$WORK/base" && "$WORK/base/test" >"$WORK/base/run.log" 2>&1 ||
	{ echo "unmutated test fails"; cat "$WORK/base/build.log" "$WORK/base/run.log"; exit 1; }

# T1: a worker that failed to be created is taken for running.
mutate T1 '	error = kthread_create(file_async_worker, NULL, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0)
		return error;
' '	atomic_store_release(&file_async_running, 1U);
	error = kthread_create(file_async_worker, NULL, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0)
		return error;
'
# T2: a file is turned on with no worker to send for it.
mutate T2 '		if (atomic_load_acquire(&file_async_running) == 0U)
			return EAGAIN;' ''
# T3: the owner, the generation and the credential change without the registry's lock.
mutate T3 '	irq = spin_lock_irqsave(&file_async_lock);

	previous = file->f_signal_cred;' '	irq = 0;

	previous = file->f_signal_cred;' '	atomic_int_store_release(&file->f_signal_owner, owner);

	spin_unlock_irqrestore(&file_async_lock, irq);' '	atomic_int_store_release(&file->f_signal_owner, owner);
	(void)irq;'
# T4: the last close takes the file'"'"'s entries out of the list without the registry'"'"'s lock.
mutate T4 '	/* Takes the file'"'"'s entries out of the list. */
	irq = spin_lock_irqsave(&file_async_lock);

	link = &file_async_entries;
	while (*link != NULL) {
		entry = *link;' '	/* Takes the file'"'"'s entries out of the list. */
	irq = 0;

	link = &file_async_entries;
	while (*link != NULL) {
		entry = *link;' '	cred = file->f_signal_cred;
	file->f_signal_cred = NULL;

	spin_unlock_irqrestore(&file_async_lock, irq);' '	cred = file->f_signal_cred;
	file->f_signal_cred = NULL;
	(void)irq;'
# T5: a change marks the entries without the registry'"'"'s lock.
mutate T5 '	irq = spin_lock_irqsave(&file_async_lock);

	for (entry = file_async_entries; entry != NULL; entry = entry->next) {
		if (entry->key != key)' '	irq = 0;

	for (entry = file_async_entries; entry != NULL; entry = entry->next) {
		if (entry->key != key)' '	spin_unlock_irqrestore(&file_async_lock, irq);

	/* Wakes the worker once the lock is no longer held. */' '	(void)irq;

	/* Wakes the worker once the lock is no longer held. */'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
