#!/bin/sh
# Mutation check of tests/vm-lock-table-host-test.c.
#
#   sh tests/vm-lock-table-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vm/vm-lock-table.c;
# the test must FAIL for it (the copy is passed to the test script as TREE).
# Prints `Tn: KILLED` or `Tn: SURVIVED` and exits 1 if any mutation survived,
# did not build or did not apply exactly once.  Nothing is removed: without a
# WORKDIR a new directory is made under build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-lock-table-mut.XXXXXX")}
mkdir -p "$WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
VM = "src/kern/vm"
TABLE = "vm-lock-table.c"
FILES = ("vm-lock-table.c", "vm-lock-table.h", "object-internal.h")

# (id, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("T1",
     "\t\t\tlock_table_place(table, index, right);\n",
     "\t\t\t(void)lock_table_place;\n\t\t\tkern_free(right);\n",
     "a cut in the middle drops the right side"),
    ("T2",
     "if (range == NULL || range->start >= start)",
     "if (range == NULL || range->start > start)",
     "a removal from the left edge is taken for a split"),
    ("T3",
     "left->charge == right->charge &&\n\t\t    left->anon == right->anon) {",
     "left->charge == right->charge) {",
     "a merge ignores the anonymous booking"),
    ("T4",
     "if (pending && (range->flags & VM_LOCK_RANGE_PENDING) == 0) {",
     "if (pending && (range->flags & VM_LOCK_RANGE_PENDING) == 0 && !pending) {",
     "a removal of the pending ranges takes settled ones"),
    ("T5",
     "\t\ttable->bytes -= high - low;\n",
     "",
     "a removal leaves the byte count"),
    ("T6",
     "while (read > 0 && table->ranges[read - 1U]->start > record->start)",
     "while (read > 0 && table->ranges[read - 1U]->start > record->start &&\n"
     "\t\t    record == records)",
     "only the first record of a list moves the ones above it"),
    ("T7",
     "if (above != NULL && above->start < record->start + record->size)",
     "if (above != NULL && above->start < record->start)",
     "records of a list may reach into each other"),
]

bad = 0
for ident, old, new, what in MUTATIONS:
    tree = os.path.join(work, ident)
    os.makedirs(os.path.join(tree, VM), exist_ok=True)
    for name in FILES:
        shutil.copy(os.path.join(root, VM, name), os.path.join(tree, VM, name))
    with open(os.path.join(root, VM, TABLE)) as stream:
        text = stream.read()
    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    with open(os.path.join(tree, VM, TABLE), "w") as stream:
        stream.write(text.replace(old, new, 1))
    run = subprocess.run(
        ["sh", os.path.join(root, "tests/vm-lock-table-host-test.sh"),
         os.path.join(tree, "work")],
        env=dict(os.environ, TREE=tree), stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, timeout=600)
    if "BUILD FAILED" in run.stdout:
        print("%s: DID NOT BUILD -- %s" % (ident, what))
        bad += 1
    elif run.returncode == 0:
        print("%s: SURVIVED -- %s" % (ident, what))
        bad += 1
    else:
        print("%s: KILLED -- %s (status %d)" % (ident, what, run.returncode))

print("%d of %d mutations killed" % (len(MUTATIONS) - bad, len(MUTATIONS)))
sys.exit(1 if bad else 0)
PYEOF
