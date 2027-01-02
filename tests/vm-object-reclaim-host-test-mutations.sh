#!/bin/sh
# Mutation check of tests/vm-object-reclaim-host-test.c.
#
#   sh tests/vm-object-reclaim-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vm/object-cache.c; the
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-object-reclaim-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = os.path.abspath(sys.argv[2])
VM = "src/kern/vm"
SOURCE = "object-cache.c"
TEST = "tests/vm-object-reclaim-host-test.c"

# (id, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("O1", "/* Passes over a locked page, mapped at the moment or not. */\n"
     "\tif (page->locked != 0)\n\t\treturn 0;",
     "/* Passes over a locked page, mapped at the moment or not. */\n"
     "\tif (page->locked != 0 && 0)\n\t\treturn 0;",
     "a page of a locked range is written back"),
    ("O2", "if (error != EBUSY)\n\t\t\treturn ENOMEM;",
     "if (error != 0)\n\t\t\treturn ENOMEM;",
     "a busy file ends the call"),
    ("O3", "if (object == NULL || object == busy_object)",
     "if (object == NULL || (object == busy_object && 0))",
     "the pages of a busy file are offered again"),
    ("O5", "VM_OBJECT_PAGE_WRITEBACK)) != 0 ||\n\t    page->hold_count != 0)",
     "VM_OBJECT_PAGE_WRITEBACK)) != 0 ||\n\t    (page->hold_count != 0 && 0))",
     "a held page is written back"),
    ("O6", "if (busy == VM_OBJECT_RECLAIM_BUSY_MAX)",
     "if (busy == 0)", "busy files are tried without a limit"),
    ("O7", "if (budget > VM_RECLAIM_SCAN_MAX)",
     "if (budget > VM_RECLAIM_SCAN_MAX && 0)",
     "a call looks at more pages than its bound"),
    ("O8", "VM_OBJECT_SYNC_TRY |\n\t\t    VM_OBJECT_SYNC_BACKGROUND, 0, 0, 0);",
     "VM_OBJECT_SYNC_TRY, 0, 0, 0);",
     "reclaim records a lack of memory"),
]


def run_one(ident, changes):
    """Writes a copy of the sources with the changes and runs the test on it."""
    tree = os.path.join(work, ident)
    shutil.copytree(os.path.join(root, VM), os.path.join(tree, VM),
                    dirs_exist_ok=True)
    os.makedirs(os.path.join(tree, "tests"), exist_ok=True)
    shutil.copy(os.path.join(root, TEST), os.path.join(tree, TEST))
    path = os.path.join(tree, VM, SOURCE)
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
        ["sh", os.path.join(root, "tests/vm-object-reclaim-host-test.sh"),
         os.path.join(tree, "work")],
        env=dict(os.environ, TREE=tree), stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, timeout=900)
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
