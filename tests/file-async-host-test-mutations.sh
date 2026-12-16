#!/bin/sh
# Mutation check of tests/file-async-host-test.c.
#
#   sh tests/file-async-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vfs/file-async.c; the
# test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived, did not apply or did not
# build.  The unmutated source must pass first.  The tree's source is not
# changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/file-async-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
SRC=$ROOT/src/kern/vfs/file-async.c
survived=0
n=0

# build_test SOURCE OUTDIR: builds the test against the given file-async.c.
build_test() {
	cc -std=c99 -O1 -Wall -Wextra -Werror -I"$ROOT/include" -I"$ROOT/src" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -DFILE_ASYNC_TEST_SOURCE="\"$1\"" \
	    "$ROOT/tests/file-async-host-test.c" -o "$2/test" >"$2/build.log" 2>&1
}

# mutate ID OLD NEW [OLD2 NEW2]: replaces the first OLD (an exact string) with
# NEW, and then OLD2 with NEW2, in a copy and runs the test on it.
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
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

mkdir -p "$WORK/base"
build_test "$SRC" "$WORK/base" && "$WORK/base/test" >"$WORK/base/run.log" 2>&1 ||
	{ echo "unmutated test fails"; cat "$WORK/base/build.log" "$WORK/base/run.log"; exit 1; }

# M1: a change marks nothing.
mutate M1 'entry->pending = 1;' 'entry->pending = 0;'
# M2: a change marks the files of every object.
mutate M2 'if (entry->key != key)' 'if (0 && entry->key != key)'
# M3: the worker does not clear what it collected, so it would tell for ever.
mutate M3 '			entry->pending = 0;
			owner =' '			owner ='
# M4: an owner that several files name is told once for each.
mutate M4 'if (known != 0)
				continue;' 'if (known != 0 && 0)
				continue;'
# M5: turning on what is on adds a second entry.
mutate M5 'if (enable != 0 && (flags & O_ASYNC) != 0) {' 'if (0) {'
# M6: forgetting a file removes nothing.
mutate M6 'if (entry->file != file) {' 'if (1 || entry->file != file) {'
# M20: forgetting a file removes the entries of every file.
mutate M20 'if (entry->file != file) {' 'if (0 && entry->file != file) {'
# M7: turning off does not count the entry out.
mutate M7 '		if (found != NULL)
			atomic_fetch_add_relaxed(&file_async_count, (unsigned)-1);
' ''
# M8: an owner with no credential is told as if it had one.
mutate M8 'if (owner == 0 || cred == NULL)' 'if (owner == 0)'
# M9: a group is told by the sign of its number.
mutate M9 'process_signal_pgrp_id((pid_t)-owner, SIGIO, cred)' 'process_signal_pgrp_id((pid_t)owner, SIGIO, cred)'
# M10: the worker takes more owners than its array holds.
mutate M10 'count < FILE_ASYNC_BATCH;' 'count < FILE_ASYNC_BATCH + 8;'
# M11: the worker is not recorded as running once it is created.
mutate M11 '	atomic_store_release(&file_async_running, 1U);
' ''
# M12: a file is turned on with no worker to send for it.
mutate M12 '		if (atomic_load_acquire(&file_async_running) == 0U)
			return EAGAIN;' ''
# M13: a change takes the lock even with no follower.
mutate M13 '	if (atomic_load_acquire(&file_async_count) == 0U)
		return;
' ''
# M14: turning on does not set the flag.
mutate M14 'file_status_flags_update(file, O_ASYNC, O_ASYNC);' '(void)flags;'
# M15: an object that cannot be named is accepted.
mutate M15 '		if (key == NULL)
			return ENOTTY;' ''
# M16: a change does not wake the worker.
mutate M16 '	if (marked != 0)
		waitq_wake_all(&file_async_waitq);' '	(void)marked;'
# M17: turning on does not count the entry in.
mutate M17 'atomic_fetch_add_relaxed(&file_async_count, 1U);' '(void)irq;'
# M18: turning off does not clear the flag.
mutate M18 'file_status_flags_update(file, O_ASYNC, 0);' '(void)flags;'
# M19: the worker is created again when it runs.
mutate M19 '	if (atomic_load_acquire(&file_async_running) != 0U)
		return 0;
' ''
# M21: the file's object is named with the file's lock held.
mutate M21 '	flags = file_status_flags_get(file);
' '	flags = file_status_flags_get(file);
	if (enable != 0)
		key = file->f_ops->async_key(file);
'
# M22: a caller with no credential names an owner.
mutate M22 '		if (cred == NULL)
			return EPERM;' ''
# M23: the credential kept before is not given back when the owner changes.
mutate M23 '	if (previous != NULL)
		cred_release(previous);' '	(void)previous;'
# M24: the last close does not give back the credential.
mutate M24 '	if (cred != NULL)
		cred_release(cred);
	while (removed != NULL) {' '	(void)cred;
	while (removed != NULL) {'
# M25: the worker does not hold the credential it collected.
mutate M25 '			cred_ref(cred);
' ''
# M26: the worker does not give back the credential it held.
mutate M26 '			cred_release(creds[index]);
' ''
# M27: a process that took over the number is told.
mutate M27 'if (process->generation != generation) {' 'if (process->generation != generation && 0) {'
# M28: a process the credential may not signal is told.
mutate M28 'if (!signal_cred_may_send(cred, process)) {' 'if (0) {'
# M29: the members of a group are asked of no credential.
mutate M29 'process_signal_pgrp_id((pid_t)-owner, SIGIO, cred)' 'process_signal_pgrp_id((pid_t)-owner, SIGIO, NULL)'
# M30: owners of other generations are one owner.
mutate M30 '				if (generations[index] != generation)
					continue;
' ''
# M31: owners of other credentials are one owner.
mutate M31 '				if (creds[index] != cred)
					continue;
' ''
# M32: owners of other numbers are one owner.
mutate M32 '				if (owners[index] != owner)
					continue;
' ''
# M33: naming no owner keeps the generation of the last.
mutate M33 '	} else {
		generation = 0;
	}' '	}'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
