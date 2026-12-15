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
FILES="src/kern/dev/pmem.c src/kern/tmpfs/tmpfs-pages.c src/kern/tmpfs/tmpfs-pages.h src/kern/tmpfs/tmpfs.c tests/kern-pmem-charge-host-test.c"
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
mutate M5 src/kern/dev/pmem.c 's/(kern_pmem_free_uncharged\(.*?)\t\/\* Releases the run. \*\/\n\treturn pmem_release\(run\);/$1\treturn 0;/s'
# M6: kern_pmem_free_uncharged() takes the run for a kern_pmem one.
mutate M6 src/kern/dev/pmem.c 's/(kern_pmem_free_uncharged\(.*?)\t\/\* Releases the run. \*\/\n\treturn pmem_release\(run\);/$1#ifdef CONFIG_VM_COMMIT_VERIFY\n\tif (!pmem_verify_remove(run))\n\t\treturn EINVAL;\n#endif\n\treturn pmem_release(run);/s'
# M7: the debug table ignores the size of the run.
mutate M7 src/kern/dev/pmem.c 's/ && entry->size == run->size\)/)/'
# M8: kern_pmem_free() never takes a run out of the debug table.
mutate M8 src/kern/dev/pmem.c 's/\t\t\tentry->size = PMEM_VERIFY_DELETED;\n//'
# M9: a table that dropped runs still stops on a missing one.
mutate M9 src/kern/dev/pmem.c 's/if \(!result && pmem_verify_dropped != 0\)\n\t\tresult = 1;//'
# M10: kern_pmem_alloc() does not record its run.
mutate M10 src/kern/dev/pmem.c 's/(\trun->size = size;\n)#ifdef CONFIG_VM_COMMIT_VERIFY\n\tpmem_verify_add\(run\);\n#endif\n(\treturn 0;\n\}\n\n\/\*\n \* Allocates one physical RAM run a device)/$1$2/'
# M11: the tmpfs tree never frees a data page of a subtree.
mutate M11 src/kern/tmpfs/tmpfs-pages.c 's/free_data_page\(table\[slot\]\);\n\t\t\tfreed\+\+;/freed++;/'

echo "$n mutations, $survived survived or failed"
[ "$survived" = 0 ]
