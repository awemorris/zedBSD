#!/bin/sh
# Mutation check of tests/process-wait-vm-teardown-host-test.c.
#
#   sh tests/process-wait-vm-teardown-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/process.c; the
# test, built against the copy, must FAIL (its log holds a "FAIL" line; a
# build that fails does not count as killed).  Prints `mN: KILLED (the check)`
# or `mN: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived, did not apply, or did not build.  The unmutated source must PASS
# first.  The tree's source is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/proc/process.c
WORK=${1:-$ROOT/build/tmp/process-wait-vm-teardown-mut}
CC=${CC:-clang}
PYTHON=${PYTHON:-/usr/bin/python3}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it.  Returns
# 0 if it passes, 1 if it fails, 2 if it does not build.
build_run() {
	$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem "$($CC -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
		-DKERN_TEST_CHECKPOINTS -DKERN_PROCESS_TEST \
		-DPROCESS_WAIT_VM_TEARDOWN_TEST_SOURCE="\"$2\"" \
		-I"$ROOT/src/kern/proc" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" \
		"$ROOT/tests/process-wait-vm-teardown-host-test.c" \
		-o "$WORK/$1" >"$WORK/$1.log" 2>&1 || return 2
	timeout 60 "$WORK/$1" >>"$WORK/$1.log" 2>&1 && return 0
	return 1
}

# mutate ID OLD NEW [OLD2 NEW2]: replaces the first OLD (an exact string) with
# NEW in a copy, and likewise OLD2 with NEW2 when given, and runs the test.
mutate() {
	id=$1
	n=$((n + 1))
	if ! OLD=$2 NEW=$3 OLD2=${4-} NEW2=${5-} SRC=$SRC OUT=$WORK/$id.c "$PYTHON" -I -c '
import os
s = open(os.environ["SRC"]).read()
if os.environ["OLD"] not in s:
    raise SystemExit(1)
s = s.replace(os.environ["OLD"], os.environ["NEW"], 1)
if os.environ["OLD2"] != "":
    if os.environ["OLD2"] not in s:
        raise SystemExit(1)
    s = s.replace(os.environ["OLD2"], os.environ["NEW2"], 1)
open(os.environ["OUT"], "w").write(s)
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	build_run "$id" "$WORK/$id.c"
	case $? in
	0)
		echo "$id: SURVIVED"
		survived=$((survived + 1))
		;;
	1)
		if grep -q '^FAIL ' "$WORK/$id.log"; then
			echo "$id: KILLED ($(grep -m1 '^FAIL ' "$WORK/$id.log"))"
		else
			echo "$id: FAILED WITHOUT A CHECK"
			survived=$((survived + 1))
		fi
		;;
	*)
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		;;
	esac
}

build_run base "$SRC" || { echo "unmutated source fails"; cat "$WORK/base.log"; exit 1; }

# The block of the exit that hangs the hook on the space, as the source has it.
BLOCK='		borrowing = process->vfork_borrowing;
		if (dead_vmspace != NULL && dead_vmspace != &kernel_vmspace &&
		    !borrowing && !vmspace_is_borrowed(dead_vmspace)) {
			atomic_store_release(&process->vm_teardown_pending, 1U);
			process_ref(process);
			vmspace_set_teardown_hook(dead_vmspace,
			    process_vm_teardown_done, process);
		}'

# m1: the exit hangs no hook on the address space.
mutate m1 '			vmspace_set_teardown_hook(dead_vmspace,
			    process_vm_teardown_done, process);' '			(void)0;'
# m2: the hook is hung without a reference of the process for it.
mutate m2 '			process_ref(process);
			vmspace_set_teardown_hook' '			vmspace_set_teardown_hook'
# m3: the teardown is not marked pending.
mutate m3 'atomic_store_release(&process->vm_teardown_pending, 1U);' '(void)0;'
# m4: a vfork child that borrows its parent'"'"'s space gets a hook too.
mutate m4 '!borrowing && !vmspace_is_borrowed' '!vmspace_is_borrowed'
# m5: the wait of a commit does not wait for the teardown.
mutate m5 '			process_wait_vm_commit(child);' '			(void)0;'
# m6: process_wait() does not wait for the teardown.
mutate m6 '	process_wait_vm_commit(process);
	process_free_mem(process);' '	process_free_mem(process);'
# m7: the hook leaves the mark pending.
mutate m7 '	atomic_store_release(&process->vm_teardown_pending, 0U);
	waitq_wake_all' '	waitq_wake_all'
# m8: the hook does not wake the waiters.
mutate m8 '	waitq_wake_all(&process->vm_teardown_waitq);

	spin_unlock_irqrestore(&process->vm_teardown_lock, irq);' '	spin_unlock_irqrestore(&process->vm_teardown_lock, irq);'
# m9: the hook keeps its reference of the process.
mutate m9 '	process_release(process);
}

/*
 * Says that a wait' '}

/*
 * Says that a wait'
# m10: the wait for the teardown does not look at the mark.
mutate m10 'while (atomic_load_acquire(&process->vm_teardown_pending) != 0U) {' 'while (process == NULL) {'
# m11: the wait for the teardown cannot be ended by a kill.
mutate m11 'sequence, deadline,
		    WAITQ_KILLABLE);' 'sequence, deadline,
		    0);'
# m11b: the wait for the teardown sleeps interruptibly.
mutate m11b 'sequence, deadline,
		    WAITQ_KILLABLE);' 'sequence, deadline,
		    WAITQ_INTERRUPTIBLE);'
# The place where the exit puts the space off to the reaper, as the source has it.
PUT='	/* vmspace destruction may enter VFS and is performed by the reaper. */
	if (dead_vmspace != NULL && dead_vmspace != &kernel_vmspace)
		vmspace_put_deferred(dead_vmspace);'
# The borrower'"'"'s end of count, in the section under the locks.
END='		if (borrowing && dead_vmspace != NULL)
			vmspace_borrow_end(dead_vmspace);'
# m12: the mark and the hook are set after the tree lock is let go (the old order).
mutate m12 "$BLOCK" '		borrowing = process->vfork_borrowing;' "$PUT" '	if (dead_vmspace != NULL && dead_vmspace != &kernel_vmspace) {
		if (!process->vfork_borrowing && !vmspace_is_borrowed(dead_vmspace)) {
			atomic_store_release(&process->vm_teardown_pending, 1U);
			process_ref(process);
			vmspace_set_teardown_hook(dead_vmspace,
			    process_vm_teardown_done, process);
		}
		vmspace_put_deferred(dead_vmspace);
	}'
# m12b: only the mark is set after the lock is let go.
mutate m12b '			atomic_store_release(&process->vm_teardown_pending, 1U);
			process_ref(process);' '			process_ref(process);' "$PUT" '	atomic_store_release(&process->vm_teardown_pending, 1U);
	if (dead_vmspace != NULL && dead_vmspace != &kernel_vmspace)
		vmspace_put_deferred(dead_vmspace);'
# m13: the commit does not ask for the queued space.
mutate m13 '	(void)vmspace_reap_owned(process_vm_teardown_done, process);
' ''
# m14: the commit asks for the queued space even when none is pending.
mutate m14 '	if (atomic_load_acquire(&process->vm_teardown_pending) == 0U)
		return;
	(void)vmspace_reap_owned' '	(void)vmspace_reap_owned'
# m15: the hook does not take the wait'"'"'s lock for the wakeup.
mutate m15 '	irq = spin_lock_irqsave(&process->vm_teardown_lock);

	atomic_store_release(&process->vm_teardown_pending, 0U);' '	irq = 0;

	atomic_store_release(&process->vm_teardown_pending, 0U);'
# m16: the wait for the teardown sleeps without its lock held.
mutate m16 '	irq = spin_lock_irqsave(&process->vm_teardown_lock);
	while (' '	irq = 0;
	while ('
# m17: a borrower is still counted when it lets go.
mutate m17 "$END" '		(void)0;'
# m18: a borrower stops being counted after it let go of the space.
mutate m18 "$END" '		(void)0;' "$PUT" '	if (dead_vmspace != NULL && dead_vmspace != &kernel_vmspace)
		vmspace_put_deferred(dead_vmspace);
	if (borrowing && dead_vmspace != NULL)
		vmspace_borrow_end(dead_vmspace);'
# m18b: a borrower stops being counted after its lender is let go.
mutate m18b "$END" '		(void)0;' '	if (final_cleanup)
		process_vfork_release(process);' '	if (final_cleanup) {
		process_vfork_release(process);
		if (borrowing && dead_vmspace != NULL)
			vmspace_borrow_end(dead_vmspace);
	}'
# m19: a kill of the waiter does not end the wait.
mutate m19 '		if (error == EINTR)
			break;' '		if (error == EINTR)
			continue;'
# m20: a long wait says nothing.
mutate m20 '	kern_logf("kern: wait' '	if (0) kern_logf("kern: wait'
# m21: a long wait says so with the lock held.
mutate m21 '		spin_unlock_irqrestore(&process->vm_teardown_lock, irq);

		/* Long:' '		/* Long:' '		irq = spin_lock_irqsave(&process->vm_teardown_lock);
	}
	spin_unlock' '	}
	spin_unlock'
# m22: a long wait is given up when its time is out.
mutate m22 '		irq = spin_lock_irqsave(&process->vm_teardown_lock);
	}
	spin_unlock' '		irq = spin_lock_irqsave(&process->vm_teardown_lock);
		if (error == ETIMEDOUT)
			break;
	}
	spin_unlock'
# m23: a long wait goes on with no deadline.
mutate m23 '			deadline = sched_ticks() +
			    kern_ms_to_ticks(PROCESS_VM_TEARDOWN_REPORT_MS);
			if (!reported)' '			deadline = 0;
			if (!reported)'
# m24: the wait has no time limit for the first sleep.
mutate m24 'deadline = sched_ticks() + kern_ms_to_ticks(PROCESS_VM_TEARDOWN_REPORT_MS);' 'deadline = 0;'
# m25: the mark stays set when the space has a borrower.
mutate m25 '&& !vmspace_is_borrowed(dead_vmspace)) {' ') {'
# m26: a wait that is not to block waits for the space all the same.
mutate m26 '			if (!event->no_hang)
				process_wait_vm_commit(child);' '			process_wait_vm_commit(child);'
# m27: the select does not mark the wait as one that is not to block.
mutate m27 '	event->no_hang = (options & WNOHANG) != 0;' '	event->no_hang = 0;'
# m28: the wait for the teardown never asks for its space again.
mutate m28 '		if (atomic_load_acquire(&process->vm_teardown_pending) != 0U)
			(void)vmspace_reap_owned(process_vm_teardown_done,
			    process);' '		(void)0;'
# m29: the wait for the teardown says so at every interval.
mutate m29 '			if (!reported) {' '			if (reported >= 0) {'
# m30: the wait for the teardown asks for its space without looking at the mark.
mutate m30 '		if (atomic_load_acquire(&process->vm_teardown_pending) != 0U)
			(void)vmspace_reap_owned(process_vm_teardown_done,
			    process);' '		(void)vmspace_reap_owned(process_vm_teardown_done,
		    process);'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
