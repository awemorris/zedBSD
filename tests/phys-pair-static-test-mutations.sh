#!/bin/sh
# Mutation check of tests/phys-pair-static-test.sh.
#
#   sh tests/phys-pair-static-test-mutations.sh [WORKDIR]
#
# The copies are made in new directories under WORKDIR (default: a new
# directory under TMPDIR, or build/tmp); nothing is removed.
#
# For each call of vm_phys_freed(), vm_phys_kernel_freed(), vm_phys_take()
# and vm_phys_kernel_take() under src/kern, makes a copy of the tree's
# src/kern with that one call replaced by a no-op and runs the check on it;
# the check must FAIL.  Prints one line per call and the count; exits 1 if
# any survived.  The further checks of the test (the direct calls of
# the HAL, the fork's claim of a run, the floor of a caller inside the
# metadata lock, the rollback's stop, the pairs of runs of maps) are mutated
# one by one after the calls.
# Not mutated here: the books' own functions (phys.c), the takes
# that are not before a HAL allocation (the fork's and the mprotect's), and
# the two notes of one function that cover each other within a window (entry.c,
# pmem.c), and the take of the window books (dev/hal-window.c), which is
# before a call of the HAL's window and not before an allocation; the host
# tests of those (vm-phys-take, kern-malloc-charge, kern-pmem-charge,
# hal-window) kill them.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
BASE=${TMPDIR:-$ROOT/build/tmp}
mkdir -p "$BASE"
WORK=${1:-$(mktemp -d "$BASE/phys-pair-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import re
import shutil
import tempfile
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
CALL = re.compile(r"\bvm_phys_(kernel_)?(freed|take)\s*\(")
tree = tempfile.mkdtemp(prefix="tree-", dir=work)
shutil.copytree(os.path.join(root, "src/kern"), os.path.join(tree, "src/kern"))

SKIP = ("src/kern/vm/phys.c", "src/kern/vm/vmspace-fork.c",
        "src/kern/vm/vmspace-unmap.c", "src/kern/entry.c", "src/kern/dev/pmem.c",
        "src/kern/dev/hal-window.c")
targets = []
for directory, _, names in sorted(os.walk(os.path.join(tree, "src/kern"))):
    for name in sorted(names):
        if not name.endswith(".c"):
            continue
        path = os.path.join(directory, name)
        if os.path.relpath(path, tree) in SKIP:
            continue
        lines = open(path, errors="replace").read().split("\n")
        for number, line in enumerate(lines):
            stripped = line.strip()
            if stripped.startswith(("*", "/*", "//")):
                continue
            if CALL.search(line) and "vm_phys_" in line and not line.startswith("vm_phys"):
                if re.match(r"^\s*(static\s+)?(int|void|size_t)\b", line):
                    continue
                targets.append((path, number))

bad = 0
for path, number in targets:
    original = open(path, errors="replace").read()
    lines = original.split("\n")
    saved = lines[number]
    # A call that is the whole statement becomes a no-op; one inside a
    # condition is made to always report success.
    if re.match(r"^\s*vm_phys_(kernel_)?(freed|take)\(.*\);\s*$", saved):
        lines[number] = re.sub(r"vm_phys_(kernel_)?(freed|take)\(.*\);", "(void)0;", saved)
    else:
        lines[number] = re.sub(r"vm_phys_(kernel_)?(freed|take)\([^()]*\)", "0", saved)
    open(path, "w").write("\n".join(lines))
    run = subprocess.run(["sh", os.path.join(root, "tests/phys-pair-static-test.sh"), tree],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    open(path, "w").write(original)
    label = "%s:%d" % (os.path.relpath(path, tree), number + 1)
    if run.returncode == 0:
        # A take of a pair of takes in one function, or a free covered by a
        # neighbour, is reported rather than hidden.
        print("%s: SURVIVED  %s" % (label, saved.strip()))
        bad += 1
    else:
        print("%s: KILLED" % label)

# The mutations of the further checks: (label, file, text found exactly once,
# replacement).
EXTRA = [
    ("direct hal_space_create", "src/kern/vm/vmspace.c",
     "vm->space = vm_space_create();", "vm->space = hal_space_create();"),
    ("direct hal_task_create", "src/kern/proc/thread.c",
     "thread->task = vm_task_create(process->vmspace->space,",
     "thread->task = hal_task_create(process->vmspace->space,"),
    ("direct hal_task_fork_current", "src/kern/proc/process.c",
     "task = vm_task_fork_current(child->vmspace->space, 0);",
     "task = hal_task_fork_current(child->vmspace->space, 0);"),
    ("direct hal_space_map in a fault", "src/kern/vm/vmspace-fault.c",
     "map_attr = vm_object_page_map_attr(object_page, map_attr, &isync_stamp);\n\t\tstatus = vm_space_map(vm->space,",
     "map_attr = vm_object_page_map_attr(object_page, map_attr, &isync_stamp);\n\t\tstatus = hal_space_map(vm->space,"),
    ("a second direct hal_space_map in the fork", "src/kern/vm/vmspace-fork.c",
     "\t\tstatus = vm_space_map(copy->space,", "\t\tstatus = hal_space_map(copy->space,"),
    ("fork: the claim of the run is not made", "src/kern/vm/vmspace-fork.c",
     "vm_phys_take(run_pages, VM_PHYS_FLOOR_KERNEL)", "vm_phys_take(0U, VM_PHYS_FLOOR_KERNEL)"),
    ("fork: the claim of the run moves after the parent's change",
     "src/kern/vm/vmspace-fork.c",
     ("\t\tif (vm_phys_take(run_pages, VM_PHYS_FLOOR_KERNEL) != 0) {\n"
      "\t\t\tmap_error = ENOMEM;\n\t\t\tbreak;\n\t\t}\n\n"
      "\t\t/* Makes the parent's PTEs of the run read-only and flushes them. */\n",
      "\t\t/* Makes the parent's PTEs of the run read-only and flushes them. */\n",
      "\t\t/* Maps the child's pages of the run now that",
      "\t\tif (vm_phys_take(run_pages, VM_PHYS_FLOOR_KERNEL) != 0)\n\t\t\tbreak;\n"
      "\t\t/* Maps the child's pages of the run now that"),
     None),
    ("private page: the floor of the kernel is dropped", "src/kern/vm/private-page.c",
     "\t\tfloor = VM_PHYS_FLOOR_KERNEL;", "\t\tfloor = VM_PHYS_FLOOR_FRAME;"),
    ("private page: the metadata test is dropped", "src/kern/vm/private-page.c",
     "\tif (owned || ending)\n", "\tif (ending)\n"),
    ("rollback: a refused claim is forgiven", "src/kern/vm/vmspace-unmap.c",
     "\t\t\t\t    VM_PHYS_FLOOR_KERNEL) != 0)\n\t\t\t\t\tHAL_FATAL(\"VM protection rollback claim refused\");",
     "\t\t\t\t    VM_PHYS_FLOOR_KERNEL) != 0)\n\t\t\t\t\tcontinue;"),
    ("fault-around: the run of maps is never ended", "src/kern/vm/vmspace-fault.c",
     "\tvm_space_map_run_end(&run);\n", ""),
    ("fault-around: the run of maps is begun twice", "src/kern/vm/vmspace-fault.c",
     "\tvm_space_map_run_begin(&run, VM_PHYS_MAP_PAGES);\n",
     "\tvm_space_map_run_begin(&run, VM_PHYS_MAP_PAGES);\n"
     "\tvm_space_map_run_begin(&run, VM_PHYS_MAP_PAGES);\n"),
]
for label, rel, old, new in EXTRA:
    path = os.path.join(tree, rel)
    original = open(path, errors="replace").read()
    pairs = [(old, new)] if new is not None else list(zip(old[0::2], old[1::2]))
    mutated = original
    applied = True
    for was, becomes in pairs:
        if mutated.count(was) != 1:
            print("%s: NOT APPLIED (found %d times)" % (label, mutated.count(was)))
            applied = False
            break
        mutated = mutated.replace(was, becomes, 1)
    if not applied:
        bad += 1
        continue
    open(path, "w").write(mutated)
    run = subprocess.run(["sh", os.path.join(root, "tests/phys-pair-static-test.sh"), tree],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    open(path, "w").write(original)
    if run.returncode == 0:
        print("%s: SURVIVED" % label)
        bad += 1
    else:
        print("%s: KILLED" % label)
print("%d mutations, %d survived" % (len(targets) + len(EXTRA), bad))
sys.exit(1 if bad else 0)
PYEOF
