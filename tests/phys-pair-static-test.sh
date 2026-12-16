#!/bin/sh
# Static check that every give-back and take of physical memory in the kernel
# goes with a note to the books of the free memory.
#
#   sh tests/phys-pair-static-test.sh [TREE]
#
# Every call of hal_pmem_free() under src/kern must have vm_phys_freed() or
# vm_phys_kernel_freed() within FREE_WINDOW lines after it, and every call of
# hal_pmem_alloc() or hal_pmem_alloc_limited() must have vm_phys_kernel_take()
# or vm_phys_take() within TAKE_WINDOW lines before it.  The table of calls
# is printed.  The last line is "phys-pair-static-test: PASS" or "FAIL";
# the exit status is 1 on a failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${1:-$ROOT}
FREE_WINDOW=14
TAKE_WINDOW=24
exec /usr/bin/python3 - "$TREE" "$FREE_WINDOW" "$TAKE_WINDOW" <<'PYEOF'
import os
import re
import sys

tree = sys.argv[1]
free_window = int(sys.argv[2])
take_window = int(sys.argv[3])
FREED = re.compile(r"\bvm_phys_(kernel_)?freed\s*\(")
TAKE = re.compile(r"\bvm_phys_(kernel_)?take\s*\(")
FREE_CALL = re.compile(r"\bhal_pmem_free\s*\(")
ALLOC_CALL = re.compile(r"\bhal_pmem_alloc(_limited)?\s*\(")

frees = []
allocs = []
for directory, _, names in sorted(os.walk(os.path.join(tree, "src/kern"))):
    for name in sorted(names):
        if not name.endswith(".c"):
            continue
        path = os.path.join(directory, name)
        rel = os.path.relpath(path, tree)
        lines = open(path, errors="replace").read().split("\n")
        for number, line in enumerate(lines):
            stripped = line.strip()
            if stripped.startswith("*") or stripped.startswith("/*") or \
               stripped.startswith("//") or stripped.startswith("extern"):
                continue
            if FREE_CALL.search(line):
                ahead = lines[number:number + free_window + 1]
                paired = any(FREED.search(item) for item in ahead)
                frees.append((rel, number + 1, paired))
            if ALLOC_CALL.search(line):
                behind = lines[max(0, number - take_window):number + 1]
                claimed = any(TAKE.search(item) for item in behind)
                allocs.append((rel, number + 1, claimed))

bad = 0
print("hal_pmem_free sites: %d" % len(frees))
for rel, number, paired in frees:
    print("  %-40s %5d  %s" % (rel, number, "paired" if paired else "NOT PAIRED"))
    if not paired:
        bad += 1
print("hal_pmem_alloc sites: %d" % len(allocs))
for rel, number, claimed in allocs:
    print("  %-40s %5d  %s" % (rel, number, "claimed" if claimed else "NOT CLAIMED"))
    if not claimed:
        bad += 1
if not frees or not allocs:
    print("no site found")
    bad += 1
print("phys-pair-static-test: %s" % ("FAIL" if bad else "PASS"))
sys.exit(1 if bad else 0)
PYEOF
