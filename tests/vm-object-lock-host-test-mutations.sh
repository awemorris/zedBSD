#!/bin/sh
# Mutation check of tests/vm-object-lock-host-test.c.
#
#   sh tests/vm-object-lock-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vm; the test must FAIL
# for it (the copy is passed to the test script as TREE).  A mutation may edit
# more than one place to move a statement.  Prints `Tn: KILLED` or
# `Tn: SURVIVED` and exits 1 if any mutation survived, did not build or an
# edit did not apply exactly once.  Nothing is removed: without a WORKDIR a new
# directory is made under build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-object-lock-mut.XXXXXX")}
mkdir -p "$WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
VM = "src/kern/vm"
PAGE = "object-page.c"
TABLE = "vm-lock-table.c"
TREE_C = "vm-lock-tree.c"

# (id, source, [(text to find exactly once, replacement)], what the mistake is)
MUTATIONS = [
    ("T1", PAGE,
     [("\tlocked_by_range = vm_lock_tree_covers(object->lock_tree, (uint64_t)page->offset);\n",
       "\tlocked_by_range = 0;\n")],
     "a page entering the index does not ask whether a range covers it"),
    ("T2", TREE_C,
     [("offset < node->offset + node->counted)", "offset < node->offset + node->size)")],
     "a range covers its whole size instead of what it counted"),
    ("T3", PAGE,
     [("\t/* A page out of the index is not counted as locked. */\n\tpage_lock_clear(object, page);\n",
       "\t/* A page out of the index is not counted as locked. */\n\tpage->locked = 0;\n")],
     "a page leaving the index stays counted"),
    ("T4", PAGE,
     [("\t/* A page out of the index is not counted as locked. */\n\tpage_lock_clear(object, page);\n",
       "\t/* A page out of the index is not counted as locked. */\n\tif (page->locked != 0)\n\t\tobject->locked_pages--;\n")],
     "a page leaving the index keeps its mark"),
    ("T5", PAGE,
     [("\t\t\tcovered = vm_lock_tree_covers(object->lock_tree, (uint64_t)page->offset);\n",
       "\t\t\tcovered = 0;\n")],
     "a cut clears marks without asking whether another range covers the page"),
    ("T6", PAGE,
     [("\t\tobject->lock_tree = vm_lock_tree_remove(object->lock_tree, &departing);\n\n", ""),
      ("\t\t/* Keeps what is not looked at yet, and lets others in before going on. */\n",
       "\t\tobject->lock_tree = vm_lock_tree_remove(object->lock_tree, &departing);\n"
       "\t\t/* Keeps what is not looked at yet, and lets others in before going on. */\n")],
     "a cut asks before its own record is out of the tree"),
    ("T7", PAGE,
     [("\t\tright_counted = counted - tail;\n", "\t\tright_counted = counted;\n")],
     "a cut gives the right side everything that was counted"),
    ("T8", PAGE,
     [("\t\trange->offset += tail;\n", "")],
     "a cut of the head does not move the offset"),
    ("T9", PAGE,
     [("\tif (departing.counted != 0)\n\t\tobject->lock_tree = vm_lock_tree_insert(object->lock_tree, &departing);\n",
       "")],
     "the removed part is never put into the tree"),
    ("T10", PAGE,
     [("\tleft->counted += right->counted;\n", "")],
     "a join does not add the counts"),
    ("T11", TABLE,
     [("\tif (left->object != right->object)\n\t\treturn 0;\n", "")],
     "a merge does not look at the objects"),
    ("T12", TABLE,
     [("\tif (left->offset + left->size != right->offset)\n\t\treturn 0;\n", "")],
     "a merge does not look at whether the offsets run on"),
    ("T13", PAGE,
     [("\tif (page->locked != 0)\n\t\treturn;\n\n\tpage->locked = 1;\n", "\tpage->locked = 1;\n")],
     "a page that is already marked is counted again"),
    ("T14", PAGE,
     [("\t\t\tdeparting.offset = (uint64_t)page->offset;\n"
       "\t\t\tobject->lock_tree = vm_lock_tree_insert(object->lock_tree, &departing);\n",
       "\t\t\tdeparting.offset = (uint64_t)page->offset;\n")],
     "the rest of the removed part is not put back"),
    ("T15", PAGE,
     [("\t     looked < VM_OBJECT_LOCK_BATCH;\n", "\t     looked < 0x7fffffffU;\n")],
     "an extension does not stop at a batch"),
    ("T16", PAGE,
     [("\t\t\tspin_unlock_irqrestore(&object->lock, irq);\n"
       "\t\t\tirq = spin_lock_irqsave(&object->lock);\n", "")],
     "a cut does not let go of the object lock"),
    ("T17", TABLE,
     [("\t\tif (pending && (range->flags & VM_LOCK_RANGE_PENDING) == 0) {\n",
       "\t\tif (pending && (range->flags & VM_LOCK_RANGE_PENDING) == 0) {\n"
       "\t\t\tif (range->object != NULL && range->start >= start && range->start + range->size <= end)\n"
       "\t\t\t\tvm_object_lock_cut(range, range->start, range->start + range->size, NULL);\n")],
     "a settled record loses its pages in a removal of the pending ones"),
    ("T18", TABLE,
     [("\tif (left->counted != left->size)\n\t\treturn 0;\n"
       "\tif (right->counted != right->size)\n\t\treturn 0;\n", "")],
     "a merge takes ranges that are still being counted"),
]

bad = 0
for ident, source, edits, what in MUTATIONS:
    tree = os.path.join(work, ident)
    os.makedirs(os.path.join(tree, VM), exist_ok=True)
    for name in os.listdir(os.path.join(root, VM)):
        path = os.path.join(root, VM, name)
        if os.path.isfile(path):
            shutil.copy(path, os.path.join(tree, VM, name))
    with open(os.path.join(root, VM, source)) as stream:
        text = stream.read()
    applied = True
    for old, new in edits:
        count = text.count(old)
        if count != 1:
            print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
            applied = False
            break
        text = text.replace(old, new, 1)
    if not applied:
        bad += 1
        continue
    with open(os.path.join(tree, VM, source), "w") as stream:
        stream.write(text)
    run = subprocess.run(
        ["sh", os.path.join(root, "tests/vm-object-lock-host-test.sh"),
         os.path.join(tree, "work")],
        env=dict(os.environ, TREE=tree), stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, timeout=900)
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
