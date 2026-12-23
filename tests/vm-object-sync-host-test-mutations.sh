#!/bin/sh
# Mutation check of tests/vm-object-sync-host-test.c.
#
#   sh tests/vm-object-sync-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vm/object-sync.c; the
# test must FAIL for it (the copy is passed to the test script as TREE).
# Prints `Sn: KILLED` or `Sn: SURVIVED` and exits 1 if any mutation survived,
# did not build or did not apply exactly once.  Nothing is removed: without a
# WORKDIR a new directory is made under build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-object-sync-mut.XXXXXX")}
mkdir -p "$WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
SOURCE = "src/kern/vm/object-sync.c"
TEST = "tests/vm-object-sync-host-test.c"

GIVE_UP = "if (first_error == EROFS && (page->flags & VM_OBJECT_PAGE_DIRTY) != 0) {"
SETTLE = "if (error == EROFS &&\n\t\t    recorded &&\n\t\t    given_up)"

# (id, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("S1", GIVE_UP,
     "if (0) {",
     "a stopped volume's pages are given up a run at a time"),
    ("S2", GIVE_UP,
     "if (first_error != 0 && (page->flags & VM_OBJECT_PAGE_DIRTY) != 0) {",
     "any failure gives every page up at once"),
    ("S3", GIVE_UP,
     "if (first_error == EROFS) {",
     "a clean page is counted as failed"),
    ("S4", "\t\t\tpage->write_failures = VM_OBJECT_WRITE_FAILURES_MAX;\n",
     "",
     "a stopped volume's pages are tried three times"),
    ("S5", SETTLE,
     "if (error == EROFS && recorded && given_up && 0)",
     "the mount's sync fails for the old failure for ever"),
    ("S6", SETTLE,
     "if (error == EROFS && recorded && given_up >= 0)",
     "bytes whose barrier was refused are called durable"),
    ("S7", SETTLE,
     "if (error == EROFS && recorded >= 0 && given_up)",
     "a file's sync stops reporting that the volume stopped"),
    ("S8", SETTLE,
     "if (recorded && given_up)",
     "a device that does not flush is not reported"),
    ("S9", "MS_SYNC | VM_OBJECT_SYNC_RECORDED, NULL);",
     "MS_SYNC, NULL);",
     "the mount's sync does not say it reads the record"),
    ("S10", "error != EINTR && error != EACCES && error != ETIMEDOUT && error != ENXIO &&",
     "error != EINTR && error != EACCES && error != ETIMEDOUT &&",
     "a device that recovers its queues counts as a failure"),
    ("S11", "if (!selected_write && object->dirty_pages == NULL)",
     "if (!selected_write)",
     "a page stored into behind the pass is taken for given up"),
    ("S12", "\t\tobject->lost_error = first_error;\n",
     "\t\tobject->lost_error = 0;\n",
     "a loss is not kept for the mapping"),
    ("S13", "\tif (error == 0)\n\t\terror = lost;\n",
     "",
     "an msync() takes the loss and does not tell of it"),
    ("S14", "\tif (error == 0 || error == lost)\n\t\tobject->lost_error = 0;\n",
     "\tobject->lost_error = 0;\n",
     "an msync() that fails for another reason forgets the loss"),
    ("S15", "if (dropped != 0 && object->store_mapped != 0)",
     "if (dropped != 0)",
     "a loss from before a mapping is told to it"),
]

bad = 0
for ident, old, new, what in MUTATIONS:
    tree = os.path.join(work, ident)
    os.makedirs(os.path.join(tree, "src/kern/vm"), exist_ok=True)
    os.makedirs(os.path.join(tree, "tests"), exist_ok=True)
    for name in os.listdir(os.path.join(root, "src/kern/vm")):
        if name.endswith(".h"):
            shutil.copy(os.path.join(root, "src/kern/vm", name),
                        os.path.join(tree, "src/kern/vm", name))
    shutil.copy(os.path.join(root, TEST), os.path.join(tree, TEST))
    with open(os.path.join(root, SOURCE)) as stream:
        text = stream.read()
    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    with open(os.path.join(tree, SOURCE), "w") as stream:
        stream.write(text.replace(old, new, 1))
    run = subprocess.run(
        ["sh", os.path.join(root, "tests/vm-object-sync-host-test.sh"),
         os.path.join(tree, "work")],
        env=dict(os.environ, TREE=tree), stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, timeout=300)
    if run.returncode == 0:
        print("%s: SURVIVED -- %s" % (ident, what))
        bad += 1
    elif "BUILD FAILED" in run.stdout:
        print("%s: DID NOT BUILD -- %s" % (ident, what))
        bad += 1
    else:
        print("%s: KILLED -- %s" % (ident, what))

print("%d of %d mutations killed" % (len(MUTATIONS) - bad, len(MUTATIONS)))
sys.exit(1 if bad else 0)
PYEOF
