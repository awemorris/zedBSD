#!/bin/sh
# Mutation check of tests/vmspace-protect-host-test.c.
#
#   sh tests/vmspace-protect-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vm; the test must FAIL
# for it (the copy is passed to the test script as TREE).  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and exits 1 if any mutation survived, did not
# build or did not apply exactly once.  Nothing is removed: without a WORKDIR a
# new directory is made under build/tmp each run.
#
# The read branch of the executable cache fault is not mutated: the region's
# protection always contains the requested access, so a region that may only be
# written never takes that branch and taking write alone away there gives the
# same result.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vmspace-protect-mut.XXXXXX")}
mkdir -p "$WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
VM = "src/kern/vm"
FAULT = "vmspace-fault.c"
UNMAP = "vmspace-unmap.c"
MAP = "vmspace-map.c"
FORK = "vmspace-fork.c"
RECLAIM = "reclaim.c"

RUN_PATH = "page_prot = vm_mapping_prot(page, prot);\n\t\t\t\tif (run_size == 0)"
LOOP_PATH = "page_prot = vm_mapping_prot(page, prot);\n\n\t\t\t/* Device identity"
OLD_TERNARY = ("page_prot = (page->flags & VM_MAPPING_COW)\n"
               "\t\t\t\t    ? (prot & ~HAL_SPACE_WRITE) : prot;")
OLD_EFFECTIVE = ("\tprot = page->region->prot;\n"
                 "\tif ((page->flags & VM_MAPPING_COW) != 0)\n"
                 "\t\tprot &= ~HAL_SPACE_WRITE;\n")
FILL_MARK = ("\t\tif ((new_reservation_prot & HAL_SPACE_WRITE) != 0)\n"
             "\t\t\tpage->private_page->flags |= VM_PAGE_DIRTY;\n")

# (id, file, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("M1", FAULT,
     "\tif (readonly == 0)\n\t\treadonly = HAL_SPACE_READ;\n",
     "",
     "write alone without a store is left with no right"),
    ("M2", FAULT,
     "\tprot = vm_mapping_prot(page, page->region->prot);\n\n\t/* A visible",
     OLD_EFFECTIVE + "\n\t/* A visible",
     "the effective protection of a page takes write alone away"),
    ("M3", UNMAP,
     RUN_PATH,
     OLD_TERNARY + "\n\t\t\t\tif (run_size == 0)",
     "the run of a small mprotect takes write alone away"),
    ("M4", UNMAP,
     LOOP_PATH,
     OLD_TERNARY + "\n\n\t\t\t/* Device identity",
     "the page loop of an mprotect takes write alone away"),
    ("M5", UNMAP,
     "stores = (mapping->flags & VM_MAPPING_COW) == 0;",
     "stores = 1;",
     "a revoke does not look at the copy-on-write mark"),
    ("M6", UNMAP,
     "\t\t\tif (stores) {",
     "\t\t\tif (stores && 0) {",
     "a revoke never asks for the dirty state"),
    ("M7", FORK,
     "entry->cow_prot = vm_prot_without_store(source_region->prot);",
     "entry->cow_prot = source_region->prot & ~HAL_SPACE_WRITE;",
     "a fork takes write alone away"),
    ("M8", RECLAIM,
     "\tprot = vm_mapping_prot(page, page->region->prot);\n\n\treturn prot;",
     "\tprot = page->region->prot;\n\tif (page->flags & VM_MAPPING_COW)\n"
     "\t\tprot &= ~HAL_SPACE_WRITE;\n\n\treturn prot;",
     "the reclaim gives a copy-on-write page no right"),
    ("M9", FAULT, FILL_MARK,
     "",
     "a file page a store may reach is taken for clean"),
    ("M10", FAULT, FILL_MARK,
     FILL_MARK.replace("(new_reservation_prot & HAL_SPACE_WRITE) != 0", "1"),
     "a file page nothing may store into is kept as written"),
    ("M11", UNMAP, "vm_private_page_mark_dirty(page->private_page);",
     "continue;",
     "an mprotect lets stores into a page taken for clean"),
    ("M12", UNMAP, " || (prot & HAL_SPACE_WRITE) == 0)",
     ")",
     "every mprotect counts the pages as written"),
    ("M13", UNMAP, "if (page->private_page != NULL &&\n\t\t\t    (page->flags & VM_MAPPING_COW) == 0)",
     "if (page->private_page != NULL)",
     "an mprotect counts copy-on-write pages as written"),
    ("M14", UNMAP,
     "\t\tif ((region->flags & VM_REGION_IMMUTABLE) != 0)\n\t\t\treturn EACCES;\n\t}\n\n\t/* Takes",
     "\t\tif ((region->flags & VM_REGION_IMMUTABLE) != 0)\n\t\t\treturn EACCES;\n"
     "\t\tif (region->pages != NULL && region->pages->wire_count != 0)\n\t\t\treturn EBUSY;\n\t}\n\n\t/* Takes",
     "munmap() refuses a wired page"),
    ("M15", UNMAP,
     "\t\tif (region->hold_count != 0) {\n\t\t\terror = EAGAIN;\n\t\t\tgoto out_locked;\n\t\t}\n",
     "\t\tif (region->hold_count != 0) {\n\t\t\terror = EAGAIN;\n\t\t\tgoto out_locked;\n\t\t}\n"
     "\t\tif (region->pages != NULL && region->pages->wire_count != 0) {\n\t\t\terror = EAGAIN;\n\t\t\tgoto out_locked;\n\t\t}\n",
     "a fixed mapping refuses a wired page"),
    ("M16", UNMAP,
     "(whole->backing == VM_BACKING_FILE ||\n\t     whole->object != NULL) &&",
     "whole->backing == VM_BACKING_FILE &&",
     "the right part of shared anonymous memory starts at the object's first page"),
    ("M17", UNMAP,
     "(whole->backing == VM_BACKING_FILE ||\n\t     whole->object != NULL) &&",
     "whole->backing != VM_BACKING_FILE && whole->object != NULL &&",
     "the right part of a file mapping starts at the whole one's offset"),
    ("M18", UNMAP,
     "(a->file != NULL ||\n\t     a->object != NULL) &&",
     "a->file != NULL &&",
     "two places of a shared object that do not follow each other are joined"),
    ("M19", MAP,
     "region->backing == VM_BACKING_FILE &&\n\t\t    region->object != NULL &&",
     "region->object != NULL &&",
     "an msync() drops shared anonymous memory"),
    ("M20", MAP,
     "region->backing == VM_BACKING_FILE &&\n\t\t    region->object != NULL &&",
     "region->backing == VM_BACKING_ANON &&\n\t\t    region->object != NULL &&",
     "an msync() leaves the file out"),
    ("M21", UNMAP,
     "(whole->backing == VM_BACKING_FILE ||\n\t     whole->object != NULL) &&",
     "whole->object != NULL &&",
     "the right part of a file mapping without an object starts at the whole one's offset"),
    ("M22", UNMAP,
     "\t\t\tfor (page = region->pages; page != NULL; page = page->next)\n\t\t\t\tobject_mapping_note_dirty(page);\n",
     "",
     "an mprotect drops the stores of a shared mapping"),
    ("M23", UNMAP,
     "\tif ((prot & HAL_SPACE_WRITE) == 0) {\n\t\tfor (region = first;",
     "\tif (prot == 0) {\n\t\tfor (region = first;",
     "an mprotect that leaves read drops the stores of a shared mapping"),
    ("M24", UNMAP,
     "\t\t\t    (page->flags & (VM_MAPPING_MAPPED | VM_MAPPING_COW)) == VM_MAPPING_MAPPED)\n\t\t\t\tvm_object_mark_dirty",
     "\t\t\t    (page->flags & VM_MAPPING_MAPPED) == 0)\n\t\t\t\tvm_object_mark_dirty",
     "a failed mprotect drops the stores it let through"),
]

bad = 0
for ident, source, old, new, what in MUTATIONS:
    tree = os.path.join(work, ident)
    os.makedirs(os.path.join(tree, VM), exist_ok=True)
    for name in os.listdir(os.path.join(root, VM)):
        path = os.path.join(root, VM, name)
        if os.path.isfile(path):
            shutil.copy(path, os.path.join(tree, VM, name))
    with open(os.path.join(root, VM, source)) as stream:
        text = stream.read()
    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    with open(os.path.join(tree, VM, source), "w") as stream:
        stream.write(text.replace(old, new, 1))
    run = subprocess.run(
        ["sh", os.path.join(root, "tests/vmspace-protect-host-test.sh"),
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
        failed = [line.split(":")[0] for line in run.stdout.splitlines()
                  if ": FAIL (" in line]
        print("%s: KILLED -- %s (%s)" % (ident, what, " ".join(failed)))

print("%d of %d mutations killed" % (len(MUTATIONS) - bad, len(MUTATIONS)))
sys.exit(1 if bad else 0)
PYEOF
