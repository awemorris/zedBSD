#!/bin/sh
# Mutation check of tests/vm-object-mapped-reclaim-host-test.c.
#
#   sh tests/vm-object-mapped-reclaim-host-test-mutations.sh [WORKDIR]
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-object-mapped-mut.XXXXXX")}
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
TEST = "tests/vm-object-mapped-reclaim-host-test.c"

# (id, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("M1", "~(VM_OBJECT_PAGE_ERROR | VM_OBJECT_PAGE_ISYNCED)) != 0)\n"
     "\t\treturn 0;\n\n\t/* So is one that is held",
     "~(VM_OBJECT_PAGE_ERROR | VM_OBJECT_PAGE_ISYNCED |\n"
     "\t    VM_OBJECT_PAGE_DIRTY)) != 0)\n"
     "\t\treturn 0;\n\n\t/* So is one that is held",
     "a dirty page is taken"),
    ("M2", "if (page->locked != 0)\n\t\treturn 0;\n\n\t/* A page many places",
     "if (page->locked != 0 && 0)\n\t\treturn 0;\n\n\t/* A page many places",
     "a page of a locked range is taken"),
    ("M3", "\t\tvm_object_page_store_mark(page);\n"
     "\tpage->flags &= ~VM_OBJECT_PAGE_BUSY;",
     "\t\t(void)0;\n"
     "\tpage->flags &= ~VM_OBJECT_PAGE_BUSY;",
     "a store seen at the revoke is lost"),
    ("M4", "if ((observed & HAL_SPACE_PAGE_DIRTY) != 0)\n"
     "\t\tvm_object_page_store_mark(page);\n"
     "\tpage->flags &= ~VM_OBJECT_PAGE_BUSY;\n"
     "\twaitq_wake_all(&object->page_waitq);\n",
     "page->flags &= ~VM_OBJECT_PAGE_BUSY;\n"
     "\twaitq_wake_all(&object->page_waitq);\n"
     "\tif ((observed & HAL_SPACE_PAGE_DIRTY) != 0)\n"
     "\t\tvm_object_page_store_mark(page);\n",
     "the page is let go before its dirtiness is recorded"),
    ("M5", "\t\t\tobject_mapped_revoke(object, page);\n",
     "\t\t\tobject_mapped_revoke(object, page);\n"
     "\t\t\tif (page->mappings == NULL) {\n"
     "\t\t\t\tbool enabled;\n"
     "\t\t\t\tunsigned long irq;\n"
     "\t\t\t\tvm_metadata_enter();\n"
     "\t\t\t\tenabled = vm_object_registry_lock();\n"
     "\t\t\t\tirq = spin_lock_irqsave(&object->lock);\n"
     "\t\t\t\tvm_object_page_index_remove(object, page);\n"
     "\t\t\t\tspin_unlock_irqrestore(&object->lock, irq);\n"
     "\t\t\t\tvm_object_registry_unlock(enabled);\n"
     "\t\t\t\tvm_metadata_leave();\n"
     "\t\t\t\tvm_object_free_page(page);\n"
     "\t\t\t\treturn 0;\n"
     "\t\t\t}\n",
     "an unmapped page is freed at once"),
    ("M6", "if ((mapping->region->prot & HAL_SPACE_EXEC) != 0)",
     "if ((mapping->region->prot & HAL_SPACE_EXEC) != 0 && 0)",
     "code a program runs is taken"),
    ("M7", "if ((mapping->flags & VM_MAPPING_BUSY) != 0)\n\t\t\treturn 0;",
     "if ((mapping->flags & VM_MAPPING_BUSY) != 0 && 0)\n\t\t\treturn 0;",
     "a mapping a fault works on is taken"),
    ("M8", "/* Ends the operation and drops the reference the selection took. */\n"
     "\tvm_object_operation_end(object);\n",
     "/* Ends the operation and drops the reference the selection took. */\n",
     "the operation the selection counted is never ended"),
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
        ["sh", os.path.join(root, "tests/vm-object-mapped-reclaim-host-test.sh"),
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
