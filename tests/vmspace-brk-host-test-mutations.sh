#!/bin/sh
# Runs mutation tests against tests/vmspace-brk-host-test.sh.
# Each mutant introduces one deliberate defect into a copy of
# src/kern/vm/vmspace-unmap.c; the host test must FAIL on every mutant.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/src/kern/vm/vmspace-unmap.c"
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/vmspace-brk-mutations.XXXXXX")

# Verifies clean tree passes first.
out=$(sh "$ROOT/tests/vmspace-brk-host-test.sh" "$WORK/clean" 2>&1) || {
	echo "CLEAN FAILED:"
	echo "$out"
	exit 1
}
echo "CLEAN: PASS"

failed=0

run_mutant() {
	id="$1"
	desc="$2"
	expr="$3"
	mtree="$WORK/$id/tree"
	mkdir -p "$mtree/src/kern"
	ln -s "$ROOT/src/kern/vm" "$mtree/src/kern/vm-orig"
	mkdir -p "$mtree/src/kern/vm"
	for f in "$ROOT/src/kern/vm/"*; do
		base=$(basename "$f")
		if [ "$base" != "vmspace-unmap.c" ]; then
			ln -s "$f" "$mtree/src/kern/vm/$base"
		fi
	done
	perl -0pe "$expr" "$SRC" > "$mtree/src/kern/vm/vmspace-unmap.c"
	if cmp -s "$SRC" "$mtree/src/kern/vm/vmspace-unmap.c"; then
		echo "$id ($desc): MUTATION DID NOT APPLY"
		failed=$((failed + 1))
		return
	fi
	if out=$(TREE="$mtree" sh "$ROOT/tests/vmspace-brk-host-test.sh" "$WORK/$id/build" 2>&1); then
		echo "$id ($desc): SURVIVED"
		echo "$out"
		failed=$((failed + 1))
	else
		first_fail=$(printf '%s\n' "$out" | grep -m1 'FAIL' || printf '%s\n' "$out" | tail -n 1)
		echo "$id ($desc): KILLED ($first_fail)"
	fi
}

# M1: Free pages before calling hal_space_unmap (use-after-free of translation).
run_mutant "M1" "free pages before unmap" \
	's/\/\* Removes hardware translations in bounded batches before freeing any frame\. \*\/\n\tbatch_bytes = \(size_t\)BRK_UNMAP_BATCH_PAGES \* PAGE_SIZE;\n\tfor \(address = start; address < end; address \+= chunk\) \{\n\t\tchunk = \(size_t\)\(end - address\);\n\t\tif \(chunk > batch_bytes\)\n\t\t\tchunk = batch_bytes;\n\n\t\tunmapped = hal_space_unmap\(vm->space, \(void \*\)address, chunk\);\n\t\tif \(unmapped != HAL_OK\)\n\t\t\tHAL_FATAL\("brk space unmap failed"\);\n\t\}/(void)batch_bytes; (void)chunk; (void)unmapped;/ && s/free_vm_page\(vm, page, 0\);/free_vm_page(vm, page, 0); (void)hal_space_unmap(vm->space, (void *)start, end - start);/g'

# M2: Do not re-read brk endpoints/region after dropping locks during wait.
run_mutant "M2" "skip re-read after shrink wait" \
	's/vm_metadata_enter\(\);\n\t\t\trwlock_wlock\(&vm->lock\);\n\t\t\tcontinue;/vm_metadata_enter();\n\t\t\trwlock_wlock(\&vm->lock);\n\t\t\tbreak;/'

# M3: Remove the 512-page batching cap in brk_free_pages.
run_mutant "M3" "unbounded single unmap instead of 512-page batches" \
	's/if \(chunk > batch_bytes\)\n\t\t\tchunk = batch_bytes;/(void)batch_bytes;/'

# M4: Wait on brk region fault even when growing brk.
run_mutant "M4" "wait on brk fault during grow" \
	's/if \(new_end < old_end && region != NULL && region->hold_count != 0\)/if (new_end != old_end \&\& region != NULL \&\& region->hold_count != 0)/'

# M5: Do not wait for a fork that is copying the space.
run_mutant "M5" "change the break under a running fork" \
	's/if \(new_end != old_end && vm->forking\)/if (0)/'

if [ "$failed" -ne 0 ]; then
	echo "vmspace-brk-host-test-mutations: FAIL ($failed)"
	exit 1
fi

echo "vmspace-brk-host-test-mutations: PASS"
