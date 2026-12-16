#!/bin/sh
# Mutation check of tests/phys-pair-static-test.sh.
#
#   sh tests/phys-pair-static-test-mutations.sh [WORKDIR]
#
# For each call of vm_phys_freed(), vm_phys_kernel_freed(), vm_phys_take()
# and vm_phys_kernel_take() under src/kern, makes a copy of the tree's
# src/kern with that one call replaced by a no-op and runs the check on it;
# the check must FAIL.  Prints one line per call and the count; exits 1 if
# any survived.  Not mutated here: the books' own functions (phys.c), the takes
# that are not before a HAL allocation (the fork's and the mprotect's), and
# the two notes of one function that cover each other within a window (entry.c,
# pmem.c); the host tests of those (vm-phys-take, kern-malloc-charge,
# kern-pmem-charge) kill them.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/phys-pair-mut}
mkdir -p "$WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import re
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
CALL = re.compile(r"\bvm_phys_(kernel_)?(freed|take)\s*\(")
tree = os.path.join(work, "tree")
shutil.rmtree(tree, ignore_errors=True)
shutil.copytree(os.path.join(root, "src/kern"), os.path.join(tree, "src/kern"))

SKIP = ("src/kern/vm/phys.c", "src/kern/vm/vmspace-fork.c",
        "src/kern/vm/vmspace-unmap.c", "src/kern/entry.c", "src/kern/dev/pmem.c")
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
print("%d mutations, %d survived" % (len(targets), bad))
sys.exit(1 if bad else 0)
PYEOF
