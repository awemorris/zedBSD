#!/bin/sh
# Mutation check of tests/vm-lock-tree-host-test.c.
#
#   sh tests/vm-lock-tree-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vm/vm-lock-tree.c;
# the test must FAIL for it (the copy is passed to the test script as TREE).
# Prints `Tn: KILLED` or `Tn: SURVIVED` and exits 1 if any mutation survived,
# did not build or did not apply exactly once.  Nothing is removed: without a
# WORKDIR a new directory is made under build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-lock-tree-mut.XXXXXX")}
mkdir -p "$WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
VM = "src/kern/vm"
TREE_C = "vm-lock-tree.c"
FILES = ("vm-lock-tree.c", "vm-lock-tree.h", "vm-lock-table.h")

# (id, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("T1",
     "\tif (node->tree_left != NULL && node->tree_left->tree_end > end)\n"
     "\t\tend = node->tree_left->tree_end;\n",
     "",
     "the update does not look at the left subtree's end"),
    ("T2",
     "\tif (node->tree_right != NULL && node->tree_right->tree_end > end)\n"
     "\t\tend = node->tree_right->tree_end;\n",
     "",
     "the update does not look at the right subtree's end"),
    ("T3",
     "\tend = node->offset + node->counted;\n",
     "\tend = 0;\n",
     "the update leaves out the node's own end"),
    ("T4",
     "\troot->tree_left = node;\n\n"
     "\t/* The lowered node first: the new root reads what it now holds. */\n"
     "\tlock_tree_update(node);\n",
     "\troot->tree_left = node;\n\n",
     "a left rotation does not update the lowered node"),
    ("T5",
     "\troot->tree_right = node;\n\n"
     "\t/* The lowered node first: the new root reads what it now holds. */\n"
     "\tlock_tree_update(node);\n",
     "\troot->tree_right = node;\n\n",
     "a right rotation does not update the lowered node"),
    ("T6",
     "\troot->tree_left = node;\n\n"
     "\t/* The lowered node first: the new root reads what it now holds. */\n"
     "\tlock_tree_update(node);\n"
     "\tlock_tree_update(root);\n",
     "\troot->tree_left = node;\n\n"
     "\t/* The lowered node first: the new root reads what it now holds. */\n"
     "\tlock_tree_update(node);\n",
     "a left rotation does not update the raised node"),
    ("T7",
     "\troot->tree_right = node;\n\n"
     "\t/* The lowered node first: the new root reads what it now holds. */\n"
     "\tlock_tree_update(node);\n"
     "\tlock_tree_update(root);\n",
     "\troot->tree_right = node;\n\n"
     "\t/* The lowered node first: the new root reads what it now holds. */\n"
     "\tlock_tree_update(node);\n",
     "a right rotation does not update the raised node"),
    ("T8",
     "\troot->tree_left = lock_tree_extract_min(root->tree_left, minimum);\n"
     "\troot = lock_tree_balance(root);\n",
     "\troot->tree_left = lock_tree_extract_min(root->tree_left, minimum);\n",
     "the way back from the extraction does not rebalance"),
    ("T9",
     "\tif ((uintptr_t)first < (uintptr_t)second)\n\t\treturn 1;\n",
     "\tif ((uintptr_t)first < (uintptr_t)second)\n\t\treturn 0;\n",
     "equal offsets are not ordered by address"),
    ("T10",
     "node->tree_left->tree_end > offset",
     "node->tree_left->tree_end >= offset",
     "the search goes left when the left subtree only reaches the offset"),
    ("T11",
     "\t\t\tnode = node->tree_left;\n\t\telse\n",
     "\t\t\tnode = node->tree_right;\n\t\telse\n",
     "the search always goes right"),
]

bad = 0
for ident, old, new, what in MUTATIONS:
    tree = os.path.join(work, ident)
    os.makedirs(os.path.join(tree, VM), exist_ok=True)
    for name in FILES:
        shutil.copy(os.path.join(root, VM, name), os.path.join(tree, VM, name))
    with open(os.path.join(root, VM, TREE_C)) as stream:
        text = stream.read()
    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    with open(os.path.join(tree, VM, TREE_C), "w") as stream:
        stream.write(text.replace(old, new, 1))
    run = subprocess.run(
        ["sh", os.path.join(root, "tests/vm-lock-tree-host-test.sh"),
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
