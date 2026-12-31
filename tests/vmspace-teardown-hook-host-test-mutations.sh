#!/bin/sh
# Mutation check of tests/vmspace-teardown-hook-host-test.c.
#
#   sh tests/vmspace-teardown-hook-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vm/vmspace.c; the
# test, built against the copy, must FAIL (its log holds a "FAIL" line; a
# build that fails does not count as killed).  Prints `mN: KILLED (the check)`
# or `mN: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived, did not apply, or did not build.  The unmutated source must PASS
# first.  The tree's source is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/vm/vmspace.c
WORK=${1:-$ROOT/build/tmp/vmspace-teardown-hook-mut}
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
		-DVMSPACE_TEARDOWN_HOOK_TEST_SOURCE="\"$2\"" \
		-I"$ROOT/src/kern/vm" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" \
		"$ROOT/tests/vmspace-teardown-hook-host-test.c" \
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

# v1: the end of the space calls no hook.
mutate v1 '	if (hook != NULL)
		hook(hook_argument);' '	(void)hook;
	(void)hook_argument;'
# v2: the hook runs before the regions give their commit back.
mutate v2 '	vm_metadata_enter();

	/* Starts at the first region. */' '	if (vm->teardown_hook != NULL)
		vm->teardown_hook(vm->teardown_argument);
	vm_metadata_enter();

	/* Starts at the first region. */' '	if (hook != NULL)
		hook(hook_argument);' '	(void)hook;
	(void)hook_argument;'
# v3: the hook is read from the record after the record is freed.
mutate v3 '	hook = vm->teardown_hook;
	hook_argument = vm->teardown_argument;

	/* Frees the address space itself. */
	kern_free(vm);' '	/* Frees the address space itself. */
	kern_free(vm);
	hook = vm->teardown_hook;
	hook_argument = vm->teardown_argument;'
# v4: the hook runs before the record is freed.
mutate v4 '	kern_free(vm);
	vmspace_destroy_step(VMSPACE_DESTROY_NONE, NULL);
	(void)atomic_fetch_add_relaxed(&vmspace_destroy_active, (unsigned)-1);
	if (hook != NULL)
		hook(hook_argument);' '	if (hook != NULL)
		hook(hook_argument);
	kern_free(vm);
	vmspace_destroy_step(VMSPACE_DESTROY_NONE, NULL);
	(void)atomic_fetch_add_relaxed(&vmspace_destroy_active, (unsigned)-1);'
# v5: the hook runs before the machine layer'"'"'s space is destroyed.
mutate v5 '	hal_space_destroy(vm->space);' '	if (vm->teardown_hook != NULL)
		vm->teardown_hook(vm->teardown_argument);
	hal_space_destroy(vm->space);' '	if (hook != NULL)
		hook(hook_argument);' '	(void)hook;
	(void)hook_argument;'
# v6: the hook runs while the metadata lock is held.
mutate v6 '	/* Leaves the lock. */
	vm_metadata_leave();' '	if (vm->teardown_hook != NULL)
		vm->teardown_hook(vm->teardown_argument);
	vm_metadata_leave();' '	if (hook != NULL)
		hook(hook_argument);' '	(void)hook;
	(void)hook_argument;'
# v7: the hook is dropped by a put that is not the last one.
mutate v7 '	if (refcount_put(&vm->refs))
		vmspace_destroy(vm);' '	if (vm->teardown_hook != NULL && !refcount_put(&vm->refs))
		vm->teardown_hook(vm->teardown_argument);
	else if (refcount_put(&vm->refs))
		vmspace_destroy(vm);'
# v8: the reaper takes the whole queue at once.
mutate v8 '	for (;;) {
		vm = vmspace_reap_take_first();
		if (vm == NULL)
			break;
		vmspace_destroy(vm);
		count++;
	}' '	{
		struct vmspace *list;
		unsigned long irq;

		(void)vmspace_reap_take_first;
		irq = spin_lock_irqsave(&vmspace_reap_lock);
		list = vmspace_reap_head;
		vmspace_reap_head = NULL;
		vmspace_reap_tail = NULL;
		spin_unlock_irqrestore(&vmspace_reap_lock, irq);
		while (list != NULL) {
			vm = list;
			list = list->reap_next;
			vm->reap_next = NULL;
			vmspace_destroy(vm);
			count++;
		}
	}'
# v9: taking the first space leaves the tail behind when the queue empties.
mutate v9 '		if (vmspace_reap_head == NULL)
			vmspace_reap_tail = NULL;' '		(void)0;'
# v10: an owner'"'"'s take does not move the tail.
mutate v10 '		if (vmspace_reap_tail == vm)
			vmspace_reap_tail = previous;' '		(void)0;'
# v11: an owner'"'"'s take matches the argument only.
mutate v11 '		if (vm->teardown_hook == hook &&
		    vm->teardown_argument == argument)' '		if ((void)hook, vm->teardown_argument == argument)'
# v12: an owner'"'"'s take matches the hook only.
mutate v12 '		if (vm->teardown_hook == hook &&
		    vm->teardown_argument == argument)' '		if ((void)argument, vm->teardown_hook == hook)'
# v13: an owner'"'"'s take of the head leaves the head in the queue.
mutate v13 '		else
			vmspace_reap_head = vm->reap_next;
		if (vmspace_reap_tail == vm)' '		else
			(void)0;
		if (vmspace_reap_tail == vm)'
# v14: an owner'"'"'s take unlinks the space and does not destroy it.
mutate v14 '	vmspace_destroy(vm);

	return 1;' '	return 1;'
# v15: an owner'"'"'s take leaves the next link of the space it took.
mutate v15 '		vm->reap_next = NULL;
	}

	spin_unlock_irqrestore(&vmspace_reap_lock, irq);

	if (vm == NULL)
		return 0;' '	}

	spin_unlock_irqrestore(&vmspace_reap_lock, irq);

	if (vm == NULL)
		return 0;'
# v16: the hook does not get its argument.
mutate v16 '	vm->teardown_argument = argument;' '	vm->teardown_argument = NULL;
	(void)argument;'
# v17: the borrower count only rises.
mutate v17 '	before = atomic_fetch_add_relaxed(&vm->borrowers, (unsigned)-1);' '	before = 1U;'
# v18: a borrowed space is reported as free.
mutate v18 '	return atomic_load_acquire(&vm->borrowers) != 0U;' '	return 0;'
# v19: the kernel'"'"'s own space gets a hook.
mutate v19 '	if (vm == NULL || vm == &kernel_vmspace)
		return;

	/* The caller'"'"'s own reference' '	if (vm == NULL)
		return;

	/* The caller'"'"'s own reference'
# v20: an end of a borrow that was never begun is not caught.
mutate v20 '	HAL_ASSERT(before != 0U);' '	(void)before;'
# v21: a space with a borrower left is destroyed without notice.
mutate v21 '	HAL_ASSERT(atomic_load_acquire(&vm->borrowers) == 0U);' '	(void)0;'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
