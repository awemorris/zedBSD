#!/bin/sh
# Mutation check of tests/process-exit-robust-host-test.c on the walk of the
# robust mutexes at the end of init, on which thread is the last of a
# process, on the refusal of new processes and the count of the other
# threads that the end of init uses, and on where the teardown of init goes
# to the end of the system.
#
#   sh tests/process-exit-robust-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/process.c or
# thread.c; the test must FAIL one of its checks.  Every copy is built and
# checked by tests/process-exit-robust-host-test.sh, so the same check of the
# object guards each run.  Prints `NAME: KILLED` or `NAME: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not apply.
# The unmutated sources must PASS first.
#
# No file of the tree is changed and nothing is removed: without a WORKDIR a
# new directory is made under build/tmp each run.  A WORKDIR given by name
# must not exist yet.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir "$WORK" || exit 1
else
	WORK=$(mktemp -d "$ROOT/build/tmp/process-exit-robust-mut.XXXXXX") || exit 1
fi
echo "work directory: $WORK"
PROCESS=src/kern/proc/process.c
THREAD=src/kern/proc/thread.c
survived=0
n=0

# run_test NAME PROCESS_COPY THREAD_COPY: runs the whole test against the two.
run_test() {
	ROBUST_TEST_PROCESS_C=$2 ROBUST_TEST_THREAD_C=$3 \
		sh "$ROOT/tests/process-exit-robust-host-test.sh" "$WORK/$1" >"$WORK/$1.log" 2>&1
}

# mutate ID FILE PERL-EXPRESSION: applies the expression to a copy of FILE and
# expects the test to fail a check.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	mkdir "$WORK/$id.tree" || exit 1
	cp "$ROOT/$PROCESS" "$WORK/$id.tree/process.c" || exit 1
	cp "$ROOT/$THREAD" "$WORK/$id.tree/thread.c" || exit 1
	copy=$WORK/$id.tree/$(basename "$file")
	perl -0pi -e "$expr" "$copy" || exit 1
	if cmp -s "$ROOT/$file" "$copy"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if run_test "$id" "$WORK/$id.tree/process.c" "$WORK/$id.tree/thread.c"; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^FAIL [^(]*:[0-9]*: ' "$WORK/$id.log"; then
		echo "$id: KILLED ($(grep -m1 '^FAIL [^(]*:[0-9]*: ' "$WORK/$id.log"))"
	else
		echo "$id: FAILED WITHOUT A CHECK (see $WORK/$id.log)"
		survived=$((survived + 1))
	fi
}

run_test base "$ROOT/$PROCESS" "$ROOT/$THREAD" || {
	echo "unmutated sources fail"
	cat "$WORK/base.log"
	exit 1
}

# The exit of the process walks init's list again.
mutate exit-walks-init "$PROCESS" 's/if \(process->pid != 1\)\n\t\trobust_release_current\(\);/robust_release_current();/'
# The exit of the process walks no list.
mutate exit-walks-none "$PROCESS" 's/if \(process->pid != 1\)\n\t\trobust_release_current\(\);/if (process->pid == 0)\n\t\trobust_release_current();/'
# thread_exit() walks init's list again.
mutate thread-walks-init "$THREAD" 's/if \(!ends_init\)\n\t\trobust_release_current\(\);/if (!ends_init || ends_init)\n\t\trobust_release_current();/'
# Every thread of init counts as its end.
mutate any-thread-ends "$PROCESS" 's/(others = process_other_thread_lives_locked\(process, thread\);\n)\t\tif \(!others\)\n\t\t\tends = true;/$1\t\t(void)others;\n\t\tends = true;/'
# The last thread of a running init does not count as its end.
mutate last-thread-misses "$PROCESS" 's/(others = process_other_thread_lives_locked\(process, thread\);\n\t\tif \(!others\)\n\t\t\t)ends = true;/$1ends = false;/'
# The calling thread counts itself among the others.
mutate counts-itself "$PROCESS" 's/if \(member == excluded\)\n\t\t\tcontinue;/(void)excluded;/'
# An exiting init is not looked at.
mutate exiting-misses "$PROCESS" 's/if \(process->state == PROCESS_EXITING\) \{\n\t\t\/\* Another thread owns/if (0) {\n\t\t\/* Another thread owns/'
# The last thread of a process does not take the process with it.
mutate last-thread-owns-not "$PROCESS" 's/(if \(!others\)\n\t\t\t)owner = 1;/$1owner = 0;/'
# A thread that has committed its exit still counts as alive.
mutate committed-counts "$PROCESS" 's/if \(!member->exit_committed &&\n\t\t    member->state != THREAD_ZOMBIE/if (member->state != THREAD_ZOMBIE/'
# A zombie still counts as alive.
mutate zombie-counts "$PROCESS" 's/member->state != THREAD_ZOMBIE &&\n\t\t    (member->state != THREAD_REAPING &&\n\t\t    member->state != THREAD_DEAD\)\n\t\t\treturn true;)/$1/'
# The threads listed after the one left out are overlooked.
mutate stops-at-excluded "$PROCESS" 's/(if \(member == excluded\)\n\t\t\t)continue;/$1break;/'
# Every process is taken for init.
mutate any-process-ends "$PROCESS" 's/thread->proc->pid != 1\)\n\t\treturn false;/thread->proc == &process0)\n\t\treturn false;/'

# A new process is still made after the close.
mutate gate-not-looked-at "$PROCESS" 's/if \(closed\)\n\t\treturn EAGAIN;/if (closed && 0)\n\t\treturn EAGAIN;/'
# The close is looked at before the arguments are checked.
mutate gate-before-arguments "$PROCESS" 's/(\t\/\* Rejects a missing parent or result, or a negative PID\. \*\/\n\tif \(parent == NULL \|\| result == NULL \|\| requested_pid < 0\)\n\t\treturn EINVAL;\n\n)(\t\/\*\n\t \* Makes none .*?\n\t \*\/\n\tclosed = .*?\n\tif \(closed\)\n\t\treturn EAGAIN;\n\n)/$2$1/s'
# No other thread is ever reported.
mutate kill-reports-none "$PROCESS" 's/(remaining = process_kill_others_locked\(process\);\n\n\tspin_unlock_irqrestore\(&process->lock, irq\);\n\n\t\/\*[^\n]*\*\/\n\treturn )remaining;/$1(remaining * 0U);/'

# The teardown of init goes on as that of any process.
mutate hook-removed "$PROCESS" 's/\tif \(process->pid == 1\)\n\t\tkern_init_ended\(\);\n//'
# The end of the system is taken for another process.
mutate hook-other-pid "$PROCESS" 's/if \(process->pid == 1\)\n\t\tkern_init_ended/if (process->pid == 2)\n\t\tkern_init_ended/'
# The descriptors are closed before the end of the system.
mutate hook-after-close "$PROCESS" 's/(\t\/\* The end of init is the end.*?kern_init_ended\(\);\n\n)(.*?filedesc_destroy\(fd\);\n)/$2$1/s'

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
