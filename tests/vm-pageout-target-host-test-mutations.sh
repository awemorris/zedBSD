#!/bin/sh
# Mutation check of tests/vm-pageout-target-host-test.c.
#
#   sh tests/vm-pageout-target-host-test-mutations.sh [WORKDIR]
#
# The copies are made in new directories under WORKDIR (default: a new
# directory under TMPDIR, or build/tmp); nothing is removed.
#
# Each mutation changes one thing in a copy of src/kern/vm/pageout.c or
# phys.c; the test must FAIL for it (the copy is passed to the test script as
# TREE).  Prints `Tn: KILLED` or `Tn: SURVIVED` and exits 1 if any mutation
# survived or did not apply exactly once.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
BASE=${TMPDIR:-$ROOT/build/tmp}
mkdir -p "$BASE"
WORK=${1:-$(mktemp -d "$BASE/vm-pageout-target-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import tempfile
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
PO = "src/kern/vm/pageout.c"
P = "src/kern/vm/phys.c"
L = "src/kern/vm/vm-commit-logic.c"
H = "src/kern/vm/vm-commit-logic.h"
SOURCES = (PO, P, L, H)

# (id, file, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("T1", PO, "afresh. */\n\ttarget = 3U * vm_free_min_pages();",
     "afresh. */\n\ttarget = 1536U + 0U * vm_free_min_pages();",
     "the worker reclaims to a fixed mark"),
    ("T2", PO, "afresh. */\n\ttarget = 3U * vm_free_min_pages();",
     "afresh. */\n\t{ static size_t cached; if (cached == 0) cached = 3U * vm_free_min_pages(); target = cached; }",
     "the worker reads the mark once and keeps it"),
    ("T3", P, "return floor > minimum ? floor : minimum;",
     "return floor > minimum ? minimum : minimum;",
     "the minimum ignores the frame floor"),
    ("T4", PO, "\t\tif (error != 0)\n\t\t\treturn 1;\n\t\ttaken++;",
     "\t\tif (error != 0)\n\t\t\treturn 0;\n\t\ttaken++;",
     "a failed reclaim is reported as done"),
    ("T5", PO, "if (free_pages >= target)\n\t\t\treturn 0;",
     "if (free_pages > target)\n\t\t\treturn 0;",
     "the mark itself is not enough"),
    ("T6", PO, "if ((taken % 16U) == 0) {",
     "if ((taken % 4096U) == 0) {",
     "waiters are not woken while reclaiming"),
]

bad = 0
for ident, path, old, new, what in MUTATIONS:
    tree = tempfile.mkdtemp(prefix=ident + "-", dir=work)
    os.makedirs(os.path.join(tree, "src/kern/vm"))
    os.makedirs(os.path.join(tree, "tests"))
    for name in SOURCES:
        shutil.copy(os.path.join(root, name), os.path.join(tree, name))
    shutil.copy(os.path.join(root, "tests/vm-pageout-target-host-test.c"),
                os.path.join(tree, "tests/vm-pageout-target-host-test.c"))
    target = os.path.join(tree, path)
    text = open(target).read()
    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    open(target, "w").write(text.replace(old, new, 1))
    env = dict(os.environ, TREE=tree)
    run = subprocess.run(
        ["sh", os.path.join(root, "tests/vm-pageout-target-host-test.sh"),
         os.path.join(tree, "work")],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        timeout=600)
    if run.returncode == 0:
        print("%s: SURVIVED -- %s" % (ident, what))
        bad += 1
    elif "BUILD FAILED" in run.stdout or "NOT FOUND" in run.stdout:
        print("%s: DID NOT BUILD -- %s\n%s" % (ident, what, run.stdout[-400:]))
        bad += 1
    else:
        print("%s: KILLED -- %s" % (ident, what))
print("%d mutations, %d bad" % (len(MUTATIONS), bad))
sys.exit(1 if bad else 0)
PYEOF
