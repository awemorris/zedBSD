#!/bin/sh
# Mutation check of tests/file-pool-host-test.c.
#
#   sh tests/file-pool-host-test-mutations.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  A WORKDIR must be one that
# holds no result of an earlier run.
#
# Each mutation changes one thing in a copy of src/kern/vfs/file.c; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and exits 1 if any
# mutation survived, did not apply, or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/file-pool-mut.XXXXXX")}
RES=$(clang -print-resource-dir)
mkdir -p "$WORK"
echo "work directory: $WORK"
survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of file.c and runs the test.
mutate() {
	id=$1
	expr=$2
	if ! mkdir "$WORK/$id"; then
		echo "$id: WORK DIRECTORY NOT NEW"
		survived=$((survived + 1))
		return
	fi
	mkdir -p "$WORK/$id/src/kern/vfs" "$WORK/$id/tests"
	cp "$ROOT/src/kern/vfs/file-alloc-retry.h" "$WORK/$id/src/kern/vfs/"
	cp "$ROOT/src/kern/vfs/file.c" "$WORK/$id/src/kern/vfs/file.c"
	cp "$ROOT/tests/file-pool-host-test.c" "$WORK/$id/tests/"
	perl -0pi -e "$expr" "$WORK/$id/src/kern/vfs/file.c"
	if cmp -s "$ROOT/src/kern/vfs/file.c" "$WORK/$id/src/kern/vfs/file.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! clang -std=gnu11 -O1 -g -Wall -Wextra -ffreestanding -nostdinc \
	    -isystem "$RES/include" -DKERN_UAPI_NATIVE -I"$ROOT/include" \
	    -I"$ROOT/include/libc" -I"$ROOT/src" -fsanitize=address,undefined \
	    -ffunction-sections -fdata-sections \
	    "$WORK/$id/tests/file-pool-host-test.c" -Wl,--gc-sections \
	    -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 20 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -m1 -E '^FAIL|ERROR' "$WORK/$id/run.log"))"
	fi
}

# M1: a chunk is registered but its places are not put on the free list.
mutate M1 's/for \(i = FILE_POOL_CHUNK; i > 0U; i--\) \{\n\t\t\tchunk\[i - 1U\]\.next_free = file_pool\.free_list;\n\t\t\tfile_pool\.free_list = &chunk\[i - 1U\];\n\t\t\}//'
# M2: the count of chunks being taken is not given back.
mutate M2 's/file_pool\.growing--;//'
# M3: the chunk limit is compared with > instead of >=.
mutate M3 's/file_pool\.growing >=(\s+)file_pool\.chunk_max/file_pool.growing >$1file_pool.chunk_max/'
# M4: a place given back is not counted off.
mutate M4 's/file_pool\.used--;//'
# M5: the least limit is not applied.
mutate M5 's/if \(limit < KERN_FILE_MAX\)\n\t\tlimit = KERN_FILE_MAX;//'
# M6: the greatest limit is not applied.
mutate M6 's/if \(limit > FILE_POOL_LIMIT_MAX\)\n\t\tlimit = FILE_POOL_LIMIT_MAX;//'
# M7: a place taken is not counted.
mutate M7 's/file_pool\.used\+\+;//'
# M8: the count of chunks being taken is not raised.
mutate M8 's/file_pool\.growing\+\+;//'
# M9: the limit is the places of the chunks, not the limit itself.
mutate M9 's/file_pool\.used >= file_pool\.limit \|\|/file_pool.used >= file_pool.chunk_max * FILE_POOL_CHUNK ||/'
# M10: a place taken is not marked used.
mutate M10 's/slot->used = 1U;//'
# M11: a place is given back whether or not it is taken.
mutate M11 's/if \(slot->used != 0U\) \{/if (1) {/'
# M12: one place for every 32 KiB instead of 64 KiB.
mutate M12 's/#define FILE_POOL_BYTES_PER_FILE 65536U/#define FILE_POOL_BYTES_PER_FILE 32768U/'
# M13: a failed chunk is not reported.
mutate M13 's/if \(chunk == NULL\) \{/if (0) {/'

# M14: an unprivileged taker may take the reserve.
mutate M14 's/\(!privileged &&\n\t\t    file_pool\.used >= file_pool\.limit - file_pool\.reserve\)/(0)/'
# M15: the reserve has no least size.
mutate M15 's/if \(reserve < FILE_POOL_RESERVE_MIN\)\n\t\treserve = FILE_POOL_RESERVE_MIN;//'
# M16: the superuser is the one that may not take the reserve.
mutate M16 's/return cred_is_superuser\(cred\);/return !cred_is_superuser(cred);/'
# M17: the kernel (no calling process) may not take the reserve.
mutate M17 's/if \(cred == NULL\)\n\t\treturn 1;/if (cred == NULL)\n\t\treturn 0;/'
# M18: a small pool keeps a quarter of nothing for everyone.
mutate M18 's/if \(reserve > slots \/ 4U\)\n\t\treserve = slots \/ 4U;//'
# M19: the privileged allocation is not privileged.
mutate M19 's/return file_alloc_as\(1\);/return file_alloc_as(0);/'
# M20: a missing credential takes the thread's credential no more.
mutate M20 's/if \(cred == NULL\)\n\t\tcred = cred_current\(\);//'

# M21: a taker that finds the last chunk being taken reports a full pool.
mutate M21 's/if \(file_pool\.growing == 0U\) \{/if (1) {/'
# M22: a taker whose chunk failed does not look at the free list.
mutate M22 's/if \(file_pool\.free_list != NULL\)\n\t\t\t\tcontinue;//'
# M23: a chunk is twice as large as a page.
mutate M23 's/hal_pmem_alloc\(KERN_PAGE_SIZE, KERN_PAGE_SIZE, paddr\)/hal_pmem_alloc(2U * KERN_PAGE_SIZE, KERN_PAGE_SIZE, paddr)/'
# M24: the chunks of a limit are counted rounded down.
mutate M24 's/\(limit \+ FILE_POOL_CHUNK - 1U\) \/ FILE_POOL_CHUNK/limit \/ FILE_POOL_CHUNK/'

# M25: an open by credential takes the reserve for everyone but the superuser.
mutate M25 's/file_alloc_giving_back\(file_alloc_privileged_for\(cred\)\)/file_alloc_giving_back(!file_alloc_privileged_for(cred))/'
# M26: a pseudo file takes the reserve whoever is calling.
mutate M26 's/file_alloc_giving_back\(file_alloc_privileged_for\(NULL\)\);/file_alloc_giving_back(1);/'
# M27: a pseudo file does not give the page cache's handles back.
mutate M27 's/file = file_alloc_giving_back\(file_alloc_privileged_for\(NULL\)\);/file = file_alloc_privileged_for(NULL) ? file_alloc_privileged() : file_alloc();/'
# M28: a full pool does not ask the page cache for anything.
mutate M28 's/file_alloc, vm_object_cache_evict_one, FILE_ALLOC_EVICT_LIMIT\);/file_alloc, NULL, FILE_ALLOC_EVICT_LIMIT);/'
# M29: an open of a resolved path takes the reserve whatever class it is given.
mutate M29 's/if \(privileged != 0\)\n\t\tfile = file_alloc_privileged\(\);/if (1)\n\t\tfile = file_alloc_privileged();/'
# M30: the kernel's open of a resolved path is a user's.
mutate M30 's/return file_open_resolved_class\(resolved, flags, result, 1\);/return file_open_resolved_class(resolved, flags, result, 0);/'
# M31: an open of a resolved path for the calling thread is the kernel's.
mutate M31 's/result,\n\t    file_alloc_privileged_for\(NULL\)\);/result,\n\t    1);/'
# M32: a full pool gives back no page cache handle at all.
mutate M32 's/vm_object_cache_evict_one, FILE_ALLOC_EVICT_LIMIT\);/vm_object_cache_evict_one, 0U);/'
# M33: an open of a resolved path is a user's whatever class it is given.
mutate M33 's/if \(privileged != 0\)\n\t\tfile = file_alloc_privileged\(\);\n\telse/if (0)\n\t\tfile = file_alloc_privileged();\n\telse/'

# M34: file.limit= below the least table is taken as it is.
mutate M34 's/if \(number < KERN_FILE_MAX\)\n\t\treturn KERN_FILE_MAX;//'
# M35: file.limit= above the machine's limit is taken as it is.
mutate M35 's/if \(number > computed\)\n\t\treturn computed;//'
# M36: the log line does not say a boot parameter set the limit.
mutate M36 's/given \? " \(boot parameter\)" : ""/""/'
# M37: file.limit= is not looked at.
mutate M37 's/limit = file_pool_limit_given\(limit, text, &given\);/given = 0;/'

# M38: a chunk comes from the kernel heap, not the page allocator.
mutate M38 's/if \(hal_pmem_alloc\(KERN_PAGE_SIZE, KERN_PAGE_SIZE, paddr\) != HAL_OK\) \{\n\t\tvm_phys_kernel_cancel\(1U\);\n\t\treturn NULL;\n\t\}/*paddr = 0;\n\treturn kern_calloc(1, KERN_PAGE_SIZE);/'
# M39: the page of a chunk is not given back.
mutate M39 's/\(void\)hal_pmem_free\(&paddr, KERN_PAGE_SIZE\);//'
# M40: the page of a chunk is not cleared.
mutate M40 's/kern_memset\(chunk, 0, KERN_PAGE_SIZE\);//'
# M41: a page with no kernel address is not given back.
mutate M41 's/\(void\)hal_pmem_free\(paddr, KERN_PAGE_SIZE\);//'
# M42: a taker is not stopped from being preempted while it takes a chunk.
mutate M42 's/kern_preempt_disable\(\);//'
# M43: preemption is not let on again.
mutate M43 's/if \(preempt_off\)\n\t\tkern_preempt_enable\(\);//'
# M44: a pool that is taking a chunk may be set up again.
mutate M44 's/ \|\| file_pool\.growing != 0U\)\) \{/)) {/'
# M45: the address of a chunk's page is not kept.
mutate M45 's/file_pool\.chunks\[file_pool\.chunk_count\]\.paddr = paddr;//'
# M46: a chunk's page is not counted or claimed.
mutate M46 's/\tif \(vm_phys_kernel_take\(1U\) != 0\)\n\t\treturn NULL;\n//'
# M47: a failed page does not cancel its claim.
mutate M47 's/\t\tvm_phys_kernel_cancel\(1U\);\n//'
# M48: a chunk page with no kernel address stays in the books.
mutate M48 's/(\(void\)hal_pmem_free\(paddr, KERN_PAGE_SIZE\);\n)\t\tvm_phys_kernel_freed\(1U\);\n/$1/'
# M49: a released chunk page stays in the books.
mutate M49 's/(file_pool_chunk_release\(.*?)vm_phys_kernel_freed\(1U\);/$1(void)0;/s'
# M50: a claimed page is never settled.
mutate M50 's/\tvm_phys_kernel_settle\(1U\);\n//'

# M51: the number a description is given does not count up.
mutate M51 's/atomic_u64_fetch_add_relaxed\(&file_serial_last, 1U\) \+\n\t    1U;/atomic_u64_fetch_add_relaxed(&file_serial_last, 0U) +\n\t    1U;/'
# M52: the number is made from the address of the description.
mutate M52 's/file->f_serial = atomic_u64_fetch_add_relaxed\(&file_serial_last, 1U\) \+\n\t    1U;/file->f_serial = (uint64_t)((uintptr_t)file \/ sizeof(*file));/'
# M53: the description is given no number.
mutate M53 's/file->f_serial = atomic_u64_fetch_add_relaxed\(&file_serial_last, 1U\) \+\n\t    1U;//'
# M54: the first number is zero.
mutate M54 's/atomic_u64_fetch_add_relaxed\(&file_serial_last, 1U\) \+\n\t    1U;/atomic_u64_fetch_add_relaxed(&file_serial_last, 1U);/'

if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) not killed"
	exit 1
fi
echo "all mutations killed"
