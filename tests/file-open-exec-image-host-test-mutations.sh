#!/bin/sh
# Mutation check of tests/file-open-exec-image-host-test.c.
#
#   sh tests/file-open-exec-image-host-test-mutations.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  A WORKDIR must be one that
# holds no result of an earlier run.
#
# Each mutation changes one thing in a copy of src/kern/vfs/file.c; the test
# must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and exits 1 if any
# mutation survived, did not apply, or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/file-exec-image-mut.XXXXXX")}
RES=$(clang -print-resource-dir)
mkdir -p "$WORK"
echo "work directory: $WORK"
survived=0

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
	cp "$ROOT/tests/file-open-exec-image-host-test.c" "$WORK/$id/tests/"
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
	    "$WORK/$id/tests/file-open-exec-image-host-test.c" -Wl,--gc-sections \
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

# M1: the type check moves after the backend open (the FIFO open sleeps first).
mutate M1 's/\tif \(exec_image != 0 &&\n\t    inode->i_descriptor_alias == 0U &&\n\t    inode->i_type != INODE_REG\) \{\n\t\tpath_release\(&found\);\n\t\terror = EACCES;\n\t\tgoto fail_file;\n\t\}\n//; s/(\t\/\* A node that stands for a descriptor gives back that descriptor\. \*\/)/\tif (exec_image != 0 \&\& inode->i_descriptor_alias == 0U \&\&\n\t    inode->i_type != INODE_REG) {\n\t\tpath_release(&file->f_path);\n\t\terror = EACCES;\n\t\tgoto fail_file;\n\t}\n\n$1/'

# M2: a descriptor alias is refused too.
mutate M2 's/(if \(exec_image != 0 &&\n)\t    inode->i_descriptor_alias == 0U &&\n/$1/'

# M3: the exec open does not ask for the check.
mutate M3 's/(file_openat_common\(context, NULL, path, O_RDONLY, 0, result, )1\)/${1}0)/'

# M4: the check is made for a FIFO only.
mutate M4 's/inode->i_type != INODE_REG\) \{\n\t\tpath_release\(&found\);\n\t\terror = EACCES;/inode->i_type == INODE_FIFO) {\n\t\tpath_release(&found);\n\t\terror = EACCES;/'

# M5: the plain open gets the check too.
mutate M5 's/(return file_openat_common\(context, cred, path, flags, mode, result, )0\)/${1}1)/'

if [ "$survived" -ne 0 ]; then
	echo "file-open-exec-image-host-test-mutations: FAIL"
	exit 1
fi
echo "file-open-exec-image-host-test-mutations: PASS"
