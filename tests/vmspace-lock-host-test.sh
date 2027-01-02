#!/bin/sh
# Builds and runs tests/vmspace-lock-host-test.c.
#
#   sh tests/vmspace-lock-host-test.sh [WORKDIR]
#
# Built with the sanitizers, every case in a process of its own, once as the
# kernel is built and once with the statistics checked against the pages
# (VM_RECLAIM_STAT_VERIFY).  TREE (default: the top of this tree) names the
# tree the kernel sources are read from; the mutation script points it at a
# mutated copy.  CASES names the cases to run and VARIANTS the builds
# (plain, verify); the default is all of both.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
CASES=${CASES:-queue_skips_wired two_mappings cow_moves_wire cow_unwired fork_child swapped_then_locked wire_swapped wire_backing_busy busy_not_read pinned_no_wait track_after_unlock fault_fails_untracked lock_twice rollback race_unlock race_unmap race_fixed race_protect race_unmap_then_fail busy_serializes kill_waiting kill_populating fork_during_lock rlimit system_limit ranges_max unmap_locked fixed_locked spare_nomem_unmap spare_nomem_fixed spare_nomem_unlock brk_shrink brk_shrink_middle brk_shrink_large destroy prot_none shared_file stack_deep ranges_args drain lock_order lock_limit refused_destroy over_room random short_user_waits short_nothing_held short_user_eintr short_copy_enomem map_other_error fault_flag_nested short_file_read short_no_object_reclaim short_fork_owned write_fails_moves_on short_ending_floor short_frame_no_sleep short_frame_metadata_owned no_swap_file_page no_swap_scan_bound no_swap_pinned_clean vm_reclaim_one_order file_marks file_offset file_leave file_two_spaces file_large file_race file_kill file_rollback sync_locked memory_counts memory_counts_file memory_measure memory_measure_file memory_measure_large}
VARIANTS=${VARIANTS:-plain verify}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vmspace-lock.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

VM=$TREE/src/kern/vm
failed=0
for variant in $VARIANTS; do
	define=
	if [ "$variant" = verify ]; then
		define=-DVM_RECLAIM_STAT_VERIFY
	fi
	if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
	    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
	    -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 $define \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
	    -no-pie -Wl,--unresolved-symbols=ignore-all \
	    "$ROOT/tests/vmspace-lock-host-test.c" \
	    "$VM/vmspace.c" "$VM/vmspace-map.c" "$VM/vmspace-region.c" \
	    "$VM/vmspace-fault.c" "$VM/vmspace-fork.c" "$VM/vmspace-unmap.c" \
	    "$VM/vmspace-metadata.c" "$VM/page-track.c" "$VM/private-page.c" \
	    "$VM/reclaim.c" "$VM/vm-data-limit.c" "$VM/vmspace-copy.c" \
	    "$VM/vmspace-lock.c" "$VM/vm-lock-table.c" \
	    "$VM/vm-lock-tree.c" "$VM/object-page.c" \
	    "$TREE/src/kern/exec/exec-stack.c" \
	    "$TREE/src/kern/proc/resource.c" \
	    -o "$WORK/test-$variant" >"$WORK/build-$variant.log" 2>&1; then
		echo "BUILD FAILED (see $WORK/build-$variant.log)"
		exit 1
	fi
	for name in $CASES; do
		ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/test-$variant" "$name" >"$WORK/$variant-$name.log" 2>&1
		status=$?
		if [ "$status" -ne 0 ]; then
			echo "$variant $name: FAIL (status $status, see $WORK/$variant-$name.log)"
			failed=1
		else
			echo "$variant $name: PASS"
		fi
	done
done

if [ "$failed" -ne 0 ]; then
	echo "vmspace-lock-host-test: FAIL"
	exit 1
fi
echo "vmspace-lock-host-test: PASS"
exit 0
