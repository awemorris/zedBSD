#!/bin/sh
# Static check of how the exec path opens the files it reads (BUG-860).
#
#   sh tests/exec-open-callers-static-test.sh
#
# An exec must refuse a FIFO or a device before the backend open can sleep
# or run a hook, so every image it opens (the target, a `#!` interpreter,
# the ELF interpreter) goes through file_open_exec_image().  src/kern/exec/
# exec.c must hold no file_openat( call, and must call file_open_exec_image(
# three times.  Prints PASS, or what is wrong and exits 1.  Nothing is
# written.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
fail=0
f=src/kern/exec/exec.c

if grep -n -E '(^|[^_[:alnum:]])file_openat\(' "$f"; then
	echo "$f: a file_openat( call is left"
	fail=1
fi
n=$(grep -c -E '(^|[^_[:alnum:]])file_open_exec_image\(' "$f")
if [ "$n" -ne 3 ]; then
	echo "$f: expected 3 file_open_exec_image( calls, found $n"
	fail=1
fi
if ! grep -q 'file_open_exec_image(' include/kern/file.h; then
	echo "include/kern/file.h: no file_open_exec_image declaration"
	fail=1
fi

if [ "$fail" -ne 0 ]; then
	echo "exec-open-callers-static-test: FAIL"
	exit 1
fi
echo "exec-open-callers-static-test: PASS"
