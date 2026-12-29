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
# is printed.  Three more checks hold the claims that no pair finds:
#  - the calls of hal_space_map(), hal_space_create(), hal_task_create() and
#    hal_task_fork_current() (and hal_space_map_device()) in src/kern are the
#    ones allowed, since the rest go through the wrappers of vm-phys-hal.h;
#  - the fork claims what a run's tables may take before it changes the
#    parent's PTEs of the run and before the child's pages of the run are
#    mapped without a claim of their own;
#  - the page of a caller inside the metadata lock is claimed against the
#    floor of the kernel;
#  - the rollback of a protection change stops the kernel when its claim is
#    refused;
#  - each file under src/kern begins as many runs of maps
#    (vm_space_map_run_begin()) as it ends (vm_space_map_run_end()), since a
#    run left open keeps its claim for ever.
# The last line is "phys-pair-static-test: PASS" or "FAIL";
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

# The direct calls of the HAL that may take memory: the fork's child map
# under the claim of its run, the rollback of a protection change (claimed on
# the line before it), and the windows of the kernel's device and firmware
# maps (which claim their own tables).
DIRECT = re.compile(r"\bhal_(space_map|space_map_device|space_create|task_create|task_fork_current)\s*\(")
ALLOWED_DIRECT = {
    "src/kern/vm/vmspace-fork.c": 1,
    "src/kern/vm/vmspace-unmap.c": 1,
    "src/kern/dev/pmem.c": 2,
}
direct = {}
for directory, _, names in sorted(os.walk(os.path.join(tree, "src/kern"))):
    for name in sorted(names):
        if not name.endswith(".c"):
            continue
        path = os.path.join(directory, name)
        rel = os.path.relpath(path, tree)
        for number, line in enumerate(open(path, errors="replace").read().split("\n")):
            stripped = line.strip()
            if stripped.startswith(("*", "/*", "//", "extern")):
                continue
            if DIRECT.search(line):
                direct.setdefault(rel, []).append(number + 1)
print("direct calls of the HAL that take memory:")
for rel in sorted(set(direct) | set(ALLOWED_DIRECT)):
    found = len(direct.get(rel, []))
    allowed = ALLOWED_DIRECT.get(rel, 0)
    verdict = "ok" if found == allowed else "NOT ALLOWED"
    print("  %-40s %2d (allowed %d)  %s" % (rel, found, allowed, verdict))
    if found != allowed:
        bad += 1

# The fork's claim of a run comes before the parent's PTEs of the run are made
# read-only and before the child's pages are mapped under it.
fork_path = os.path.join(tree, "src/kern/vm/vmspace-fork.c")
fork_lines = open(fork_path, errors="replace").read().split("\n")
claimed_map = [n for n, l in enumerate(fork_lines) if re.search(r"fork_entry_map\([^;]*,\s*1\)", l)]
take = [n for n, l in enumerate(fork_lines) if re.search(r"\bvm_phys_take\(run_pages\b", l)]
prot = [n for n, l in enumerate(fork_lines) if re.search(r"\bhal_space_prot\(source->space\b", l)]
fork_ok = bool(claimed_map) and bool(take) and bool(prot) and \
    min(take) < min(prot) < min(claimed_map)
print("fork claims a run before changing the parent and mapping the child: %s" %
      ("ok" if fork_ok else "MISSING"))
if not fork_ok:
    bad += 1

# A caller inside the metadata lock claims its page against the kernel's floor.
# The same branch takes a thread that is marked as ending down to that floor.
private_path = os.path.join(tree, "src/kern/vm/private-page.c")
private_text = open(private_path, errors="replace").read()
floor_ok = re.search(
    r"owned\s*=\s*vm_metadata_owned\(\)\s*;\s*if\s*\(owned\s*\|\|\s*ending\)\s*"
    r"floor\s*=\s*VM_PHYS_FLOOR_KERNEL\s*;", private_text) is not None
print("page claim inside the metadata lock uses the kernel floor: %s" %
      ("ok" if floor_ok else "MISSING"))
if not floor_ok:
    bad += 1

# The rollback of a protection change stops the kernel when its claim is refused.
unmap_path = os.path.join(tree, "src/kern/vm/vmspace-unmap.c")
unmap_text = open(unmap_path, errors="replace").read()
rollback_ok = re.search(
    r"vm_phys_take\(VM_PHYS_MAP_PAGES,\s*VM_PHYS_FLOOR_KERNEL\)\s*!=\s*0\)\s*HAL_FATAL\(",
    unmap_text) is not None
print("rollback of a protection change stops when its claim is refused: %s" %
      ("ok" if rollback_ok else "MISSING"))
if not rollback_ok:
    bad += 1

# Every run of maps that is begun is ended in the same file.
RUN_BEGIN = re.compile(r"\bvm_space_map_run_begin\s*\(")
RUN_END = re.compile(r"\bvm_space_map_run_end\s*\(")
runs = {}
for directory, _, names in sorted(os.walk(os.path.join(tree, "src/kern"))):
    for name in sorted(names):
        if not name.endswith(".c"):
            continue
        path = os.path.join(directory, name)
        rel = os.path.relpath(path, tree)
        for line in open(path, errors="replace").read().split("\n"):
            stripped = line.strip()
            if stripped.startswith(("*", "/*", "//", "extern")):
                continue
            if RUN_BEGIN.search(line):
                runs.setdefault(rel, [0, 0])[0] += 1
            if RUN_END.search(line):
                runs.setdefault(rel, [0, 0])[1] += 1
print("runs of maps begun and ended:")
for rel in sorted(runs):
    begun, ended = runs[rel]
    verdict = "ok" if begun == ended else "NOT PAIRED"
    print("  %-40s %2d begun, %2d ended  %s" % (rel, begun, ended, verdict))
    if begun != ended:
        bad += 1
if not runs:
    print("  no run found")
    bad += 1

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
