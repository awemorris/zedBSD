#!/bin/sh
# Mutation check of tests/pseudo-file-ino-static-test.sh.
#
#   sh tests/pseudo-file-ino-static-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of a source; the test must FAIL.
# Prints `Mn: KILLED` or `Mn: SURVIVED`; exits 1 if any survived or did not
# apply.  Nothing is removed: a WORKDIR must be a new directory.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/pseudo-ino-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
survived=0

# mutate ID SOURCE PERL-EXPRESSION: SOURCE is syscall, file or header.
mutate() {
	id=$1
	which=$2
	expr=$3
	mkdir "$WORK/$id" || { echo "$id: WORK DIRECTORY NOT NEW"; survived=$((survived + 1)); return; }
	cp "$ROOT/src/kern/syscall.c" "$WORK/$id/syscall.c"
	cp "$ROOT/src/kern/vfs/file.c" "$WORK/$id/file.c"
	cp "$ROOT/include/kern/file.h" "$WORK/$id/file.h"
	perl -0pi -e "$expr" "$WORK/$id/$which"
	if cmp -s "$WORK/$id/$which" "$ROOT/$(case $which in syscall.c) echo src/kern/syscall.c;; file.c) echo src/kern/vfs/file.c;; *) echo include/kern/file.h;; esac)"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if SYSCALL_C="$WORK/$id/syscall.c" FILE_C="$WORK/$id/file.c" \
	    FILE_H="$WORK/$id/file.h" sh "$ROOT/tests/pseudo-file-ino-static-test.sh" "$ROOT" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -m1 '^FAIL' "$WORK/$id/run.log"))"
	fi
}

# M1: st_ino is made from the address again.
mutate M1 syscall.c 's/st_ino = \(ino_t\)file->f_serial;/st_ino = (ino_t)((uintptr_t)file \/ sizeof(*file));/'
# M2: st_ino is the address's low bits mixed with the serial.
mutate M2 syscall.c 's/st_ino = \(ino_t\)file->f_serial;/st_ino = (ino_t)(file->f_serial ^ (uintptr_t)file);/'
# M3: the serial is not part of the description.
mutate M3 file.h 's/uint64_t f_serial;/uint32_t f_serial;/'
# M4: the serial is given before the description is cleared.
mutate M4 file.c 's/(\tkern_memset\(file, 0, sizeof\(\*file\)\);\n)(\trefcount_init\(&file->f_refs, 1\);\n)(\tfile->f_serial = [^;]*;\n)/$3$1$2/s'
# M5: the serial does not use the counter.
mutate M5 file.c 's/file->f_serial = atomic_u64_fetch_add_relaxed\(&file_serial_last, 1U\) \+\n\t    1U;/file->f_serial = 1U;/'

if [ "$survived" -ne 0 ]; then
	echo "$survived mutation(s) not killed"
	exit 1
fi
echo "all mutations killed"
