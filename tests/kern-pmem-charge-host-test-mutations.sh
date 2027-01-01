#!/bin/sh
# Mutation check of tests/kern-pmem-charge-host-test.c.
#
#   sh tests/kern-pmem-charge-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of one of the kernel sources the
# test covers; tests/kern-pmem-charge-host-test.sh must FAIL for it (in at
# least one of its builds).  Prints `Mn: KILLED` or `Mn: SURVIVED`; exits 1 if
# any mutation survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/kern-pmem-charge-mut}
FILES="src/kern/dev/pmem.c src/kern/tmpfs/tmpfs-pages.c src/kern/tmpfs/tmpfs-pages.h src/kern/tmpfs/tmpfs.c include/kern/hal-window.h tests/kern-pmem-charge-host-test.c"
mkdir -p "$WORK"
survived=0
n=0

# mutate ID FILE PERL-EXPRESSION: applies the expression to FILE in a copy of the tree and runs the test.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	tree=$WORK/$id/tree
	mkdir -p "$tree"
	for f in $FILES; do
		mkdir -p "$tree/$(dirname "$f")"
		cp "$ROOT/$f" "$tree/$f"
	done
	perl -0pi -e "$expr" "$tree/$file"
	if cmp -s "$ROOT/$file" "$tree/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	TREE=$tree CCS=${CCS:-clang} sh "$ROOT/tests/kern-pmem-charge-host-test.sh" "$WORK/$id/run" >"$WORK/$id/log" 2>&1
	if grep -q "BUILD FAILED\|NOT FOUND" "$WORK/$id/log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif grep -q ": FAIL" "$WORK/$id/log"; then
		echo "$id: KILLED ($(grep -c ': FAIL' "$WORK/$id/log") builds failed)"
	else
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	fi
}

# M1: a tmpfs data page (a VM frame) goes back as a kern_pmem run.
mutate M1 src/kern/tmpfs/tmpfs-pages.c 's/kern_pmem_free_uncharged\(&run\)/kern_pmem_free(&run)/'
# M2: a tmpfs table page goes back as a VM frame.
mutate M2 src/kern/tmpfs/tmpfs-pages.c 's/(free_table_page\(\n\thal_physaddr_t entry\).*?)kern_pmem_free\(&run\)/$1kern_pmem_free_uncharged(&run)/s'
# M3: the unused frames of a tmpfs write step go back as kern_pmem runs.
mutate M3 src/kern/tmpfs/tmpfs.c 's/kern_pmem_free_uncharged\(&frames\[index\]\)/kern_pmem_free(&frames[index])/'
# M4: the unused frames lose their charge.
mutate M4 src/kern/tmpfs/tmpfs.c 's/(kern_pmem_free_uncharged\(&frames\[index\]\);\n.*?\n.*?\n)\t\tuncharge_page\(state\);/$1\t\t(void)state;/s'
# M5: kern_pmem_free_uncharged() does not release the run.
mutate M5 src/kern/dev/pmem.c 's/(kern_pmem_free_uncharged\(.*?)\t\/\* Releases the run; its pages are not in the books. \*\/\n\treturn pmem_release\(run, 0\);/$1\treturn 0;/s'
# M6: kern_pmem_free_uncharged() takes the run for a kern_pmem one.
mutate M6 src/kern/dev/pmem.c 's/(kern_pmem_free_uncharged\(.*?)\t\/\* Releases the run; its pages are not in the books. \*\/\n\treturn pmem_release\(run, 0\);/$1#ifdef CONFIG_VM_COMMIT_VERIFY\n\tif (!pmem_verify_remove(run))\n\t\treturn EINVAL;\n#endif\n\treturn pmem_release(run, 0);/s'
# M7: the debug table ignores the size of the run.
mutate M7 src/kern/dev/pmem.c 's/ && entry->size == run->size\)/)/'
# M8: kern_pmem_free() never takes a run out of the debug table.
mutate M8 src/kern/dev/pmem.c 's/\t\t\tentry->size = PMEM_VERIFY_DELETED;\n//'
# M9: a table that dropped runs still stops on a missing one.
mutate M9 src/kern/dev/pmem.c 's/if \(!result && pmem_verify_dropped != 0\)\n\t\tresult = 1;//'
# M10: kern_pmem_alloc() does not record its run.
mutate M10 src/kern/dev/pmem.c 's/(\trun->size = size;\n)#ifdef CONFIG_VM_COMMIT_VERIFY\n\tpmem_verify_add\(run\);\n#endif\n(\treturn 0;\n\}\n\n\/\*\n \* Allocates one physical RAM run a device)/$1$2/'
# M11: the tmpfs tree never frees a data page of a subtree.
mutate M11 src/kern/tmpfs/tmpfs-pages.c 's/free_leaf\(pages, table\[slot\]\);\n\t\t\tfreed\+\+;/freed++;/'

# M12: kern_pmem_alloc() does not count its pages.
mutate M12 src/kern/dev/pmem.c 's/(kern_pmem_alloc\(.*?)\tif \(vm_phys_kernel_take\(pages\) != 0\)\n\t\treturn ENOMEM;/$1/s'
# M13: kern_pmem_alloc() does not cancel its claim when the HAL fails.
mutate M13 src/kern/dev/pmem.c 's/(kern_pmem_alloc\(.*?\{\n)\t\tvm_phys_kernel_cancel\(pages\);\n/$1/s'
# M14: kern_pmem_alloc() never settles its claim.
mutate M14 src/kern/dev/pmem.c 's/(kern_pmem_alloc\(.*?)\tvm_phys_kernel_settle\(pages\);\n/$1/s'
# M15: kern_pmem_alloc_limited() does not count its pages.
mutate M15 src/kern/dev/pmem.c 's/(kern_pmem_alloc_limited\(.*?)\tif \(vm_phys_kernel_take\(pages\) != 0\)\n\t\treturn ENOMEM;/$1/s'
# M16: kern_pmem_alloc_limited() does not cancel its claim when the HAL fails.
mutate M16 src/kern/dev/pmem.c 's/(kern_pmem_alloc_limited\(.*?\{\n)\t\tvm_phys_kernel_cancel\(pages\);\n/$1/s'
# M17: a run given back stays in the books.
mutate M17 src/kern/dev/pmem.c 's/\t\tvm_phys_kernel_freed\(pages\);\n/\t\t(void)pages;\n/'
# M18: a VM frame given back is not noted freed.
mutate M18 src/kern/dev/pmem.c 's/\telse\n\t\tvm_phys_freed\(pages\);/\telse\n\t\t(void)pages;/'
# M19: a VM frame given back leaves the books of the kernel's memory.
mutate M19 src/kern/dev/pmem.c 's/\telse\n\t\tvm_phys_freed\(pages\);/\telse\n\t\tvm_phys_kernel_freed(pages);/'
# M20: the pages of a run are not rounded up.
mutate M20 src/kern/dev/pmem.c 's/\tif \(\(size % KERN_PAGE_SIZE\) != 0\)\n\t\tpages\+\+;//'

# M21: the device view's length leaves out the partial page at the start.
mutate M21 src/kern/dev/pmem.c 's/\(\(uint64_t\)size \+ offset \+ \(KERN_PAGE_SIZE - 1U\)\)/((uint64_t)size + (KERN_PAGE_SIZE - 1U))/'
# M22: the ledger is told no address when the device view was made.
mutate M22 src/kern/dev/pmem.c 's/kern_hal_window_end\(&ticket, status, \(uint64_t\)\(uintptr_t\)\*mapped\);/kern_hal_window_end(&ticket, status, 0ULL);/'
# M23: the ledger is told that every unmap worked.
mutate M23 src/kern/dev/pmem.c 's/kern_hal_window_unmapped\(KERN_HAL_WINDOW_DEVICE, \(uint64_t\)\(uintptr_t\)mapped, status\);/kern_hal_window_unmapped(KERN_HAL_WINDOW_DEVICE, (uint64_t)(uintptr_t)mapped, HAL_OK);/'
# M24: the ledger is not told where the firmware view is to be.
mutate M24 src/kern/dev/pmem.c 's/\(uint64_t\)\(uintptr_t\)mapped, \(uint64_t\)size, &ticket\);/0ULL, (uint64_t)size, &ticket);/'
# M25: on arm64 the ledger is told the physical address, not the alias the view will have.
mutate M25 include/kern/hal-window.h 's/\(KERN_HAL_WINDOW_ARM64_DIRECT_BASE \+ \(physical\)\)/(physical)/'
# M26: a range too long to count is told as empty.
mutate M26 src/kern/dev/pmem.c 's/\t\tlength = UINT64_MAX;/\t\tlength = 0;/'
# M27: a device view goes on to the HAL when the ledger refused it.
mutate M27 src/kern/dev/pmem.c 's/\tif \(error != 0\)\n\t\treturn error;\n\n(\t\/\* Maps the range; the platform)/\t(void)error;\n\n$1/'
# M28: the waiting allocation gives up a second after the caller's time.
mutate M28 src/kern/dev/pmem.c 's/waited >= kern_ms_to_ticks\(wait_ms\)/waited > kern_ms_to_ticks(wait_ms) + 1000U/'
# M29: a signal during the wait is told as a shortage.
mutate M29 src/kern/dev/pmem.c 's/\t\tif \(refused == EINTR\)\n\t\t\treturn EINTR;\n//'
# M30: a refused wait is taken for one that was made, up to a limit of tries.
mutate M30 src/kern/dev/pmem.c 's/\t\tif \(refused != 0\)\n\t\t\tbreak;\n/\t\tif (refused != 0 && ++size > 100000U)\n\t\t\tbreak;\n/'
# M31: a signal cannot cut the wait.
mutate M31 src/kern/dev/pmem.c 's/VM_STALL_RETRY_MEMORY, WAITQ_INTERRUPTIBLE\)/VM_STALL_RETRY_MEMORY, 0U)/'
# M32: every run that could not be had is logged.
mutate M32 src/kern/dev/pmem.c 's/(PMEM_REFUSAL_LOG_GAP_MS\)\)\n\t\tlog = )0;/${1}1;/'
# M33: the waiting allocation waits for any error.
mutate M33 src/kern/dev/pmem.c 's/\t\tif \(error != ENOMEM\)\n\t\t\treturn error;/\t\tif (error == 0)\n\t\t\treturn error;/'

echo "$n mutations, $survived survived or failed"
[ "$survived" = 0 ]
