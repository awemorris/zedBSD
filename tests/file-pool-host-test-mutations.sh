#!/bin/sh
# Mutation check of tests/file-pool-host-test.c.
#
#   sh tests/file-pool-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/file.c; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and exits 1 if any
# mutation survived, did not apply, or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/file-pool-mut}
RES=$(clang -print-resource-dir)
mkdir -p "$WORK"
survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of file.c and runs the test.
mutate() {
	id=$1
	expr=$2
	rm -rf "${WORK:?}/$id"
	mkdir -p "$WORK/$id/src/kern" "$WORK/$id/tests"
	cp "$ROOT/src/kern/file-alloc-retry.h" "$WORK/$id/src/kern/"
	cp "$ROOT/src/kern/file.c" "$WORK/$id/src/kern/file.c"
	cp "$ROOT/tests/file-pool-host-test.c" "$WORK/$id/tests/"
	perl -0pi -e "$expr" "$WORK/$id/src/kern/file.c"
	if cmp -s "$ROOT/src/kern/file.c" "$WORK/$id/src/kern/file.c"; then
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
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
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
# M9: the limit is not rounded down to whole chunks.
mutate M9 's/limit -= limit % FILE_POOL_CHUNK;//'
# M10: a place taken is not marked used.
mutate M10 's/slot->used = 1U;//'
# M11: a place is given back whether or not it is taken.
mutate M11 's/if \(slot->used != 0U\) \{/if (1) {/'
# M12: one place for every 32 KiB instead of 64 KiB.
mutate M12 's/#define FILE_POOL_BYTES_PER_FILE 65536U/#define FILE_POOL_BYTES_PER_FILE 32768U/'
# M13: a failed chunk is not reported.
mutate M13 's/if \(chunk == NULL\) \{\n\t\t\tspin_unlock_irqrestore\(&file_pool_lock, irq\);\n\t\t\treturn NULL;\n\t\t\}//'

# M14: an unprivileged taker may take the reserve.
mutate M14 's/\(!privileged && file_pool\.used >= slots - file_pool\.reserve\)/(0)/'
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

if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) not killed"
	exit 1
fi
echo "all mutations killed"
