#!/bin/sh
# Static check that fstat of a pipe or a socket (which have no inode) takes its
# st_ino from the number the description was given, not from where the
# description lives in the kernel, and that a description is given one when it
# is taken.  The number's behaviour runs in tests/file-pool-host-test.c.
#
#   sh tests/pseudo-file-ino-static-test.sh [ROOT]
#
# Environment: SYSCALL_C, FILE_C and FILE_H name copies of the sources to check.
# A failed check prints a line starting with "FAIL:"; the last line is
# `pseudo-file-ino-static-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
SYSCALL_C=${SYSCALL_C:-$ROOT/src/kern/syscall.c}
FILE_C=${FILE_C:-$ROOT/src/kern/vfs/file.c}
FILE_H=${FILE_H:-$ROOT/include/kern/file.h}
export SYSCALL_C FILE_C FILE_H
exec /usr/bin/python3 -I - <<'PY'
import os
import re
import sys

failed = 0


def check(ok, what):
    global failed
    if not ok:
        print("FAIL: " + what)
        failed += 1


def body(text, name):
    m = re.search(r"^" + name + r"\(\n(.*?)^}\n", text, re.S | re.M)
    return m.group(1) if m else ""


syscall = open(os.environ["SYSCALL_C"]).read()
file_c = open(os.environ["FILE_C"]).read()
file_h = open(os.environ["FILE_H"]).read()

getattr_body = body(syscall, "pseudo_file_getattr")
check(getattr_body != "", "pseudo_file_getattr is found")
check(re.search(r"st_ino\s*=\s*\(ino_t\)file->f_serial;", getattr_body)
      is not None, "st_ino is the serial of the description")
check("uintptr_t" not in getattr_body,
      "the description's address is not used in pseudo_file_getattr")

check(re.search(r"uint64_t\s+f_serial;", file_h) is not None,
      "struct file has a 64-bit f_serial")

alloc_body = body(file_c, "file_alloc_as")
check(alloc_body != "", "file_alloc_as is found")
memset_at = alloc_body.find("kern_memset(file, 0, sizeof(*file));")
serial_at = alloc_body.find("file->f_serial =")
check(memset_at >= 0 and serial_at > memset_at,
      "the serial is given after the description is cleared")
check(re.search(r"file->f_serial\s*=\s*atomic_u64_fetch_add_relaxed\("
                r"&file_serial_last,\s*1U\)\s*\+\s*1U;", alloc_body)
      is not None, "the serial counts up atomically from one")

if failed:
    print("pseudo-file-ino-static-test: FAIL")
    sys.exit(1)
print("pseudo-file-ino-static-test: PASS")
PY
