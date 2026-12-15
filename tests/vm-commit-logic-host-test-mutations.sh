#!/bin/sh
# Mutation check of tests/vm-commit-logic-host-test.c.
#
#   sh tests/vm-commit-logic-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vm/vm-commit-logic.[ch];
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived, did not apply
# exactly once or did not build.  The property run is shortened to 30000
# steps for each mutation.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/vm-commit-logic-mut}
mkdir -p "$WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import concurrent.futures
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
C = "src/kern/vm/vm-commit-logic.c"
H = "src/kern/vm/vm-commit-logic.h"

# (id, file, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("M1", C, "charge = vm_logic_max(reserved_slabs, slabs);",
     "charge = vm_logic_add(reserved_slabs, slabs);",
     "META takes the sum of the reservation and the slabs, not the larger"),
    ("M2", C, "\t\tif (prev_inside != 0 && next_inside != 0 && prev_block == next_block)\n\t\t\tshared = 1;\n",
     "",
     "the two neighbours are taken out separately, not as one set"),
    ("M3", C, "freed = vm_pt_edge_delta(prev, start, end, next, shape);",
     "freed = vm_pt_edge_delta(NULL, start, end, NULL, shape);",
     "removal returns the value of a region standing alone, not of the neighbours of the moment"),
    ("M4", C, "\tif (value % divisor != 0)\n\t\tquotient++;\n",
     "",
     "ceil becomes floor in the shared helper"),
    ("M4b", C, "commit_pages = vm_logic_ceil_div(input->commit_size, VM_COMMIT_PAGE_SIZE);",
     "commit_pages = input->commit_size / VM_COMMIT_PAGE_SIZE;",
     "region commit pages are floored"),
    ("M4c", C, "size_pages = vm_logic_ceil_div(input->size, VM_COMMIT_PAGE_SIZE);",
     "size_pages = input->size / VM_COMMIT_PAGE_SIZE;",
     "region size pages are floored"),
    ("M4d", C, "\treserved_slabs = vm_logic_ceil_div(slots, per_slab);\n\tcharge =",
     "\treserved_slabs = slots / per_slab;\n\tcharge =",
     "META slabs are floored"),
    ("M4e", C, "last_page = vm_logic_ceil_div(end, VM_COMMIT_PAGE_SIZE);",
     "last_page = end / VM_COMMIT_PAGE_SIZE;",
     "EXEC last page is floored"),
    ("M4f", C, "charge.pages = vm_logic_ceil_div(total, VM_COMMIT_PAGE_SIZE);",
     "charge.pages = total / VM_COMMIT_PAGE_SIZE;",
     "kern_malloc pages are floored"),
    ("M4g", C, "tables = vm_logic_ceil_div(slots, window->slots_per_table);",
     "tables = slots / window->slots_per_table;",
     "the window tables are floored"),
    ("M5", C, "slots.meta_class = VM_META_CLASS_F;",
     "slots.meta_class = VM_META_CLASS_R;",
     "the F row is made R"),
    ("M6", C, "\t/* A region with no protection has no mapping. */\n\tif (prot_none != 0)\n\t\treturn 0;\n",
     "",
     "PROT_NONE regions are counted in the page tables"),
    ("M6b", C, "\t\tslots.page_slots = commit_pages;\n\t\tslots.private_slots = commit_pages;\n",
     "\t\tslots.page_slots = size_pages;\n\t\tslots.private_slots = size_pages;\n",
     "an anonymous private region is priced by its size, so PROT_NONE is counted"),
    ("M7", C, "\t\t/* The page and the slab of its descriptor. */\n\t\tamount.pin_pages = 2;",
     "\t\t/* The page and the slab of its descriptor. */\n\t\tamount.pin_pages = 1;",
     "a pinned object page costs 1"),
    ("M8", C, "\t\t/* The page and the slab of the record, which the pin keeps from being returned. */\n\t\tamount.pin_pages = 2;",
     "\t\t/* The page and the slab of the record, which the pin keeps from being returned. */\n\t\tamount.pin_pages = 1;",
     "a private pin in an F pool costs 1"),
    ("M8b", C, "\t\tamount.pin_pages = 1;\n\t\tamount.private_slots = 1;",
     "\t\tamount.pin_pages = 1;\n\t\tamount.private_slots = 0;",
     "a private pin in an R pool reserves no slot"),
    ("M9", C, "if (add_pinned != 0 && pinned_after > p_limit)",
     "if (0)",
     "the P check is removed"),
    ("M9b", C, "if (add_pinned != 0 && pinned_after > p_limit)",
     "if (pinned_after > p_limit)",
     "the P check is applied to a request that pins nothing"),
    ("M9c", C, "if (add_pinned != 0 && pinned_after > p_limit)",
     "if (add_pinned != 0 && pinned_after >= p_limit)",
     "the P check is off by one"),
    ("M10", C, "user_t_limit = vm_logic_sub(limits->t_limit, limits->root_t);",
     "user_t_limit = limits->t_limit;",
     "the reserve for the superuser is removed from T"),
    ("M10b", C, "user_p_limit = vm_logic_sub(limits->p_limit, limits->root_p);",
     "user_p_limit = limits->p_limit;",
     "the reserve for the superuser is removed from P"),
    ("M11", C, "total <= VM_COMMIT_PAGE_SIZE) {",
     "total < VM_COMMIT_PAGE_SIZE) {",
     "the token budget ends one byte early"),
    ("M12", C, "} else if (input->snapshot != 0) {",
     "} else if (0) {",
     "the snapshot row is removed"),
    ("M13", C, "charge = vm_logic_mul(pages, 2U);",
     "charge = pages;",
     "an EXEC range is charged once, not twice"),
    ("M14", C, "\tif (left > VM_LOGIC_COUNT_MAX - right)\n\t\treturn VM_LOGIC_COUNT_MAX;",
     "\tif (0)\n\t\treturn VM_LOGIC_COUNT_MAX;",
     "a sum wraps"),
    ("M14b", C, "\tif (left > VM_LOGIC_COUNT_MAX / right)\n\t\treturn VM_LOGIC_COUNT_MAX;",
     "\tif (0)\n\t\treturn VM_LOGIC_COUNT_MAX;",
     "a product wraps"),
    ("M15", C, "limits.t_limit = vm_logic_sub(vm_logic_add(r0_pages, swap_pages), rres_pages);",
     "limits.t_limit = vm_logic_sub(r0_pages, rres_pages);",
     "T forgets the swap"),
    ("M16", C, "wanted = vm_logic_max(ram_pages / 16U, VM_COMMIT_MIB_PAGES(32U));",
     "wanted = vm_logic_add(ram_pages / 16U, VM_COMMIT_MIB_PAGES(32U));",
     "Wmin takes the sum of a sixteenth and the floor"),
    ("M16b", C, "wmin = vm_logic_min(wanted, usable / 2U);",
     "wmin = wanted;",
     "Wmin is not capped at half"),
    ("M17", H, "#define VM_PT_PAGES_PER_TABLE\t2U",
     "#define VM_PT_PAGES_PER_TABLE\t1U",
     "a table is charged one page, not two"),
    ("M18", C, "\tif (backing == VM_LOGIC_BACKING_DEVICE)\n\t\treturn 1;\n",
     "",
     "a PROT_NONE device region is not counted in the page tables"),
    ("M19", C, "\t\tif (next != NULL && next->present != 0) {",
     "\t\tif (0) {",
     "the next neighbour is ignored"),
    ("M19b", C, "\t\tif (prev != NULL && prev->present != 0) {",
     "\t\tif (0) {",
     "the previous neighbour is ignored"),
    ("M20", C, "shape.levels = 2U;",
     "shape.levels = 3U;",
     "riscv64 is given three levels"),
    ("M21", C, "} else if (input->shared == 0 && input->commit_size != 0) {",
     "} else if (input->commit_size != 0) {",
     "a shared file mapping with a commit size is priced as a private one"),
    ("M22", C, "limits.root_p = vm_logic_min(limits.root_t / 4U, limits.p_limit / 4U);",
     "limits.root_p = limits.root_t / 4U;",
     "the root reserve of P is not capped by P"),
    ("M22b", C, "limits.root_t = vm_logic_min(root_wanted, limits.t_limit / 4U);",
     "limits.root_t = root_wanted;",
     "the root reserve of T is not capped by T"),
    ("M23", C, "slots = vm_logic_add(max_tasks, window->extra_slots);",
     "slots = max_tasks;",
     "the window forgets the cached and retiring stacks"),
    ("M24", C, "\t\t*user_refused = 1;",
     "\t\t*user_refused = 0;",
     "a refusal by the reserve is not reported"),
    ("M25", C, "if (slabs > reserved_slabs)",
     "if (slabs >= reserved_slabs)",
     "the overrun test is off by one"),
    ("M26", C, "first_page = offset / VM_COMMIT_PAGE_SIZE;",
     "first_page = vm_logic_ceil_div(offset, VM_COMMIT_PAGE_SIZE);",
     "an EXEC range starts at the next page"),
    ("M27", C, "\t\t/* Anonymous shared memory: a mapping record for each page of the region. */\n\t\tslots.meta_class = VM_META_CLASS_R;\n\t\tslots.page_slots = size_pages;",
     "\t\t/* Anonymous shared memory: a mapping record for each page of the region. */\n\t\tslots.meta_class = VM_META_CLASS_R;\n\t\tslots.page_slots = commit_pages;",
     "an anonymous shared region is priced by its commit size"),
    ("M28", C, "to_add = vm_logic_sub(needed, current_tables);",
     "to_add = needed;",
     "the window adds all the tables it needs, not the missing ones"),
    ("M29", C, "\tif (total > t_limit)\n\t\treturn 0;",
     "\tif (total >= t_limit)\n\t\treturn 0;",
     "the swap shrink check is off by one"),
    ("M30", C, "\tif (total > t_limit)\n\t\treturn VM_COMMIT_CHECK_OVER_T;",
     "\tif (total >= t_limit)\n\t\treturn VM_COMMIT_CHECK_OVER_T;",
     "the T check is off by one"),
    ("M31", C, "\t/* Counts each level in turn. */\n\tlevels = vm_pt_levels_of(shape);\n\tlast_byte = end - 1;",
     "\t/* Counts each level in turn. */\n\tlevels = vm_pt_levels_of(shape);\n\tlast_byte = end;",
     "the delta counts the block of the byte past the range"),
    ("M32", C, "\t/* Each level needs every block between the one of the first byte and the one of the last. */\n\tlevels = vm_pt_levels_of(shape);\n\tlast_byte = end - 1;",
     "\t/* Each level needs every block between the one of the first byte and the one of the last. */\n\tlevels = vm_pt_levels_of(shape);\n\tlast_byte = end;",
     "the count for a lone range includes the block of the byte past it"),
]

CFLAGS = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-fsanitize=address,undefined"]


def run_one(mutation):
    ident, path, old, new, what = mutation
    directory = os.path.join(work, ident)
    shutil.rmtree(directory, ignore_errors=True)
    os.makedirs(os.path.join(directory, "src/kern/vm"))
    os.makedirs(os.path.join(directory, "tests"))
    for name in (C, H):
        shutil.copy(os.path.join(root, name), os.path.join(directory, name))
    shutil.copy(os.path.join(root, "tests/vm-commit-logic-host-test.c"),
                os.path.join(directory, "tests/vm-commit-logic-host-test.c"))
    target = os.path.join(directory, path)
    with open(target) as handle:
        text = handle.read()
    count = text.count(old)
    if count != 1:
        return ident, "NOT APPLIED (found %d times)" % count, what, False
    with open(target, "w") as handle:
        handle.write(text.replace(old, new, 1))
    binary = os.path.join(directory, "test")
    build = subprocess.run(
        ["cc"] + CFLAGS + ["-I" + os.path.join(root, "include"),
                           os.path.join(directory, "tests/vm-commit-logic-host-test.c"),
                           os.path.join(directory, C), "-o", binary],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if build.returncode != 0:
        return ident, "DID NOT BUILD", what + "\n" + build.stdout[:400], False
    try:
        run = subprocess.run([binary, "1", "30000"], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, timeout=180)
    except subprocess.TimeoutExpired:
        return ident, "KILLED (timeout)", what, True
    if run.returncode == 0:
        return ident, "SURVIVED", what, False
    fails = sum(1 for line in run.stdout.splitlines() if line.startswith("FAIL"))
    return ident, "KILLED (%d checks failed, exit %d)" % (fails, run.returncode), what, True


good = 0
bad = 0
with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
    for ident, state, what, ok in pool.map(run_one, MUTATIONS):
        print("%s: %s -- %s" % (ident, state, what))
        if ok:
            good += 1
        else:
            bad += 1
print("%d mutations, %d killed, %d not killed" % (good + bad, good, bad))
sys.exit(1 if bad else 0)
PYEOF
