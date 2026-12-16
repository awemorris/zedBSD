#!/bin/sh
# Mutation check of tests/tls-value-entry-static-check.sh.
#
#   sh tests/tls-value-entry-static-check-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/syscall.c or
# src/hal/x86_64/task.c; the check must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED`; exits 1 if any mutation survived or did not apply.  The
# directories under WORKDIR are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/tls-value-entry-mut}
mkdir -p "$WORK"
survived=0

# mutate ID FILE PERL-EXPRESSION
mutate() {
	id=$1
	file=$2
	expr=$3
	mkdir -p "$WORK/$id/src/kern" "$WORK/$id/src/hal/x86_64"
	cp "$ROOT/src/kern/syscall.c" "$WORK/$id/src/kern/syscall.c"
	cp "$ROOT/src/hal/x86_64/task.c" "$WORK/$id/src/hal/x86_64/task.c"
	perl -0pi -e "$expr" "$WORK/$id/$file"
	if cmp -s "$ROOT/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if TMPDIR="$WORK/$id" sh "$ROOT/tests/tls-value-entry-static-check.sh" "$WORK/$id" \
	    >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# Unmutated copy first: it must pass.
mkdir -p "$WORK/M0/src/kern" "$WORK/M0/src/hal/x86_64"
cp "$ROOT/src/kern/syscall.c" "$WORK/M0/src/kern/syscall.c"
cp "$ROOT/src/hal/x86_64/task.c" "$WORK/M0/src/hal/x86_64/task.c"
if TMPDIR="$WORK/M0" sh "$ROOT/tests/tls-value-entry-static-check.sh" "$WORK/M0" >"$WORK/M0/run.log" 2>&1; then
	echo "M0 (unmutated): PASS"
else
	echo "M0 (unmutated): FAIL"
	exit 1
fi

S=src/kern/syscall.c
T=src/hal/x86_64/task.c
# M1: thread_create does not check the value.
mutate M1 $S 's/if \(!kern_tls_value_valid\(args\[3\], vm_layout\.user_limit\)\)\n\t\treturn -EINVAL;\n//'
# M2: thread_create checks it after the thread exists.
mutate M2 $S 's/(\tif \(!kern_tls_value_valid\(args\[3\], vm_layout\.user_limit\)\)\n\t\treturn -EINVAL;\n)(.*?error = thread_create\(process, args\[0\], args\[1\], &thread\);\n)/$2$1/s'
# M3: thread_create checks it only after the id buffer is pinned.
mutate M3 $S 's/(\tif \(!kern_tls_value_valid\(args\[3\], vm_layout\.user_limit\)\)\n\t\treturn -EINVAL;\n)(.*?error = uaccess_pin\(args\[5\], sizeof\(tid\), HAL_SPACE_WRITE, &pin\);\n\tif \(error != 0\)\n\t\treturn -error;\n)/$2$1/s'
# M4: thread_create refuses with another error.
mutate M4 $S 's/(if \(!kern_tls_value_valid\(args\[3\], vm_layout\.user_limit\)\)\n\t\treturn )-EINVAL;/${1}-EPERM;/'
# M5: thread_self does not check the value.
mutate M5 $S 's/\t\tif \(!kern_tls_value_valid\(args\[1\], vm_layout\.user_limit\)\)\n\t\t\treturn -EINVAL;\n//'
# M6: thread_self checks after the register is written.
mutate M6 $S 's/(\t\tif \(!kern_tls_value_valid\(args\[1\], vm_layout\.user_limit\)\)\n\t\t\treturn -EINVAL;\n)(\t\thal_task_set_tls\(curthread->task, args\[1\]\);\n)/$2$1/'
# M7: thread_self refuses with another error.
mutate M7 $S 's/(if \(!kern_tls_value_valid\(args\[1\], vm_layout\.user_limit\)\)\n\t\t\treturn )-EINVAL;/${1}-EPERM;/'
# M8: the ptrace register set does not check fs_base.
mutate M8 $T 's/ \|\|\n\t    !amd64_user_address_valid\(registers->fs_base\)\)/)/'
# M9: the ptrace register set checks fs_base only after the frame is written.
mutate M9 $T 's/ \|\|\n\t    !amd64_user_address_valid\(registers->fs_base\)\)\n\t\treturn -1;\n/)\n\t\treturn -1;\n/; s/(\tframe->rip = registers->rip;\n)/$1\tif (!amd64_user_address_valid(registers->fs_base))\n\t\treturn -1;\n/'
# M10: the ptrace register set accepts a bad fs_base silently.
mutate M10 $T 's/(\t    !amd64_user_address_valid\(registers->fs_base\)\)\n\t\treturn )-1;/${1}0;/'

echo "survived: $survived"
[ $survived -eq 0 ]
