#!/bin/sh
# Mutation check of tests/robust-release-host-test.c.
#
#   sh tests/robust-release-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/proc/robust.c; the
# test must FAIL for it.  A copy without a change is run first and must PASS.
# Prints `ID: KILLED` or `ID: SURVIVED` and exits 1 if the unchanged copy
# failed, or any mutation survived, did not build or did not apply exactly
# once.
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/robust-release-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = os.path.abspath(sys.argv[2])
PROC = "src/kern/proc"

# (id, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("R1", "walk->short_memory = 1;", "walk->short_memory = 0;",
     "a lack of memory in the walk is not marked"),
    ("R2", "thread->vm_exit_deadline = UINT64_MAX;\n",
     "thread->vm_exit_deadline = UINT64_MAX;\n\tprocess->robust_deadline = 1;\n",
     "the deadline is decided at the start of the walk"),
    ("R3", "thread->vm_exit_deadline = 0;\n", "",
     "the thread stays marked after the walk"),
    ("R4", "thread->vm_exit_deadline = UINT64_MAX;\n", "",
     "the thread is not marked for the walk"),
]


def run_one(ident, changes):
    """Writes a copy of the sources with the changes and runs the test on it."""
    tree = os.path.join(work, ident)
    os.makedirs(os.path.join(tree, PROC), exist_ok=True)
    for name in ("robust.c", "robust-logic.c"):
        shutil.copy(os.path.join(root, PROC, name), os.path.join(tree, PROC, name))
    path = os.path.join(tree, PROC, "robust.c")
    with open(path) as stream:
        text = stream.read()
    for old, new in changes:
        count = text.count(old)
        if count != 1:
            return None, "NOT APPLIED (found %d times)" % count
        text = text.replace(old, new, 1)
    with open(path, "w") as stream:
        stream.write(text)
    run = subprocess.run(
        ["sh", os.path.join(root, "tests/robust-release-host-test.sh"),
         os.path.join(tree, "work")],
        env=dict(os.environ, TREE=tree), stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, timeout=600)
    if "BUILD FAILED" in run.stdout:
        return None, "DID NOT BUILD\n" + run.stdout
    return run.returncode, run.stdout


status, output = run_one("M0", [])
if status != 0:
    print("M0: the unchanged copy did not pass\n%s" % output)
    sys.exit(1)
print("M0: PASS (unchanged)")

bad = 0
for ident, old, new, what in MUTATIONS:
    status, output = run_one(ident, [(old, new)])
    if status is None:
        print("%s: %s -- %s" % (ident, output, what))
        bad += 1
    elif status == 0:
        print("%s: SURVIVED -- %s" % (ident, what))
        bad += 1
    else:
        print("%s: KILLED -- %s" % (ident, what))

print("%d of %d mutations killed" % (len(MUTATIONS) - bad, len(MUTATIONS)))
sys.exit(1 if bad else 0)
PYEOF
