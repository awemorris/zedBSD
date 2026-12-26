#!/bin/sh
# Mutation check of tests/vm-phys-take-host-test.c.
#
#   sh tests/vm-phys-take-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/vm/phys.c or
# include/kern/vm-phys-hal.h (the copy is passed to the test script as TREE);
# the test must FAIL for it.  Prints `Pn: KILLED` or `Pn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived, did not apply
# exactly once or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/vm-phys-take-mut}
mkdir -p "$WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
P = "src/kern/vm/phys.c"
H = "include/kern/vm-phys-hal.h"
SOURCES = (P, "src/kern/vm/vm-commit-logic.c", "src/kern/vm/vm-commit-logic.h",
           H, "include/kern/vm-phys.h")

# (id, file, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("P1", P, "\tenough = vm_phys_book_enough(&phys_book, floor_pages);\n\ttaken_before",
     "\tenough = 1;\n\ttaken_before",
     "the estimate never refuses"),
    ("P2", P, "\tenough = vm_phys_book_enough(&reading, floor_pages);",
     "\tenough = vm_phys_book_enough(&phys_book, floor_pages);",
     "a fresh reading is judged by the book, which may keep an older low one"),
    ("P3", P, "\t/* Asks the HAL for the exact free memory, outside the lock. */\n\thal_get_memstat(&stats);\n",
     "\thal_get_memstat(&stats);\n\tenabled = phys_lock_enter();\n\ttaken_before = vm_phys_book_refresh_start(&phys_book);\n\tphys_lock_leave(enabled);\n",
     "the count of pages taken is read after the HAL's answer"),
    ("P4", P, "\tif (!enough)\n\t\tvm_phys_book_cancel(&phys_book, pages);\n",
     "",
     "a refused claim stays in flight"),
    ("P5", P, "\tphys_note_shortage(floor, pages, freed_mark);\n",
     "\tif (floor == 99)\n\t\tphys_note_shortage(floor, pages, freed_mark);\n",
     "a refusal is not noted in the thread"),
    ("P6", P, "\t\tvm_commit_unpin(VM_COMMIT_PIN_KERNEL, pages);\n\n\t\t/* The free memory is below",
     "\n\t\t/* The free memory is below",
     "a refused kernel allocation stays counted"),
    ("P7", P, "\tvm_phys_book_settle(&phys_book, pages);\n",
     "\t(void)pages;\n",
     "a settled claim stays in flight"),
    ("P8", P, "\towed = phys_book.inflight >= pages;\n\tvm_phys_book_cancel(&phys_book, pages);\n",
     "\towed = phys_book.inflight >= pages;\n\t(void)pages;\n",
     "a cancelled claim stays in flight"),
    ("P9", P, "\tphys_freed_pages += pages;\n",
     "\t(void)pages;\n",
     "freed pages are not counted"),
    ("P10", P, "\tvm_commit_unpin(VM_COMMIT_PIN_KERNEL, pages);\n\tvm_phys_freed(pages);",
     "\tvm_phys_freed(pages);",
     "a freed kernel allocation stays counted"),
    ("P11", P, "\tvm_phys_book_write_begin(&phys_book);\n",
     "",
     "the pair of the book is written without the odd sequence number"),
    ("P12", P, "\tif (error != 0) {\n\t\t/* The books' limits refused: say so, or nothing tells which refusal a caller saw. */\n\t\tphys_report_refusal(0, pages);\n\t\treturn ENOMEM;\n\t}\n\n\t/* Claims them against",
     "\t/* Claims them against",
     "a kernel allocation is not counted against the limits"),
    ("P13", P, "\treturn (size_t)vm_fork_prealloc_pages(run_start, run_end, &shape);",
     "\t(void)shape;\n\treturn (size_t)(((run_end - run_start) / 4096U) * 6U);",
     "a fork run claims by pages, not by the tables it touches"),
    ("R1", P, "\tif (since < phys_refusal_gap_ms)\n\t\tlog = 0;\n",
     "",
     "every refusal writes a line"),
    ("R2", P, "\t\tphys_refusal_unlogged++;\n",
     "",
     "the refusals without a line are not counted"),
    ("R3", P, "\t\tphys_refusal_unlogged = 0;\n",
     "",
     "the count of the refusals without a line is never started again"),
    ("R4", P, "\t} else if ((uint64_t)pages > pinned_room) {",
     "\t} else if ((uint64_t)pages >= pinned_room) {",
     "a request that just fits the pinned limit is named as over it"),
    ("R5", P, "\tif (floor_refused) {\n\t\treason = \"floor\";",
     "\tif (floor_refused > 1) {\n\t\treason = \"floor\";",
     "a refusal by the floor is named as one of the books"),
    ("R6", P, "\t\tphys_report_refusal(0, pages);\n",
     "",
     "a refusal by the books writes nothing"),
    ("R7", P, "\t\t\tphys_refusal_gap_ms = PHYS_REFUSAL_GAP_SECOND_MS;\n",
     "\t\t\tphys_refusal_gap_ms = PHYS_REFUSAL_GAP_LATER_MS;\n",
     "the second gap is as long as the later ones"),
    ("R8", P, "\t\t\tphys_refusal_gap_ms = PHYS_REFUSAL_GAP_LATER_MS;\n",
     "\t\t\tphys_refusal_gap_ms = PHYS_REFUSAL_GAP_FIRST_MS;\n",
     "the third gap goes back to a second"),
    ("R9", P, "phys_refusal_gap_ms == 0 || since >= PHYS_REFUSAL_QUIET_MS",
     "phys_refusal_gap_ms == 0",
     "the gap never shortens again"),
    ("R10", P, "since >= PHYS_REFUSAL_QUIET_MS",
     "since > PHYS_REFUSAL_GAP_LATER_MS",
     "the gap shortens while the refusals go on"),
    ("H1", H, "\tif (vm_phys_take(table_pages, VM_PHYS_FLOOR_KERNEL) != 0)\n\t\treturn HAL_ERR_NOMEM;",
     "",
     "a map is not claimed before the HAL call"),
    ("H2", H, "\tvm_phys_settle(table_pages);\n",
     "",
     "a map's claim is never ended"),
    ("H3", H, "\tif (vm_phys_take(VM_SPACE_HAL_PAGES, VM_PHYS_FLOOR_KERNEL) != 0)\n\t\treturn NULL;",
     "",
     "a space is not claimed before the HAL call"),
    ("H4", H, "\tvm_phys_settle(VM_SPACE_HAL_PAGES);\n",
     "",
     "a space's claim is never ended"),
    ("H5", H, "\t/* Claims what a task may take. */\n\tif (vm_phys_take(KERN_THREAD_HAL_PAGES + KERN_THREAD_HAL_WINDOW_PAGES,\n\t    VM_PHYS_FLOOR_KERNEL) != 0)\n\t\treturn NULL;\n\n\t/* Creates",
     "\t/* Creates",
     "a task is not claimed before the HAL call"),
    ("H6", H, "\tvm_phys_settle(KERN_THREAD_HAL_PAGES + KERN_THREAD_HAL_WINDOW_PAGES);\n\n\t/* Reports the task, or none. */\n\treturn task;\n}\n\nstatic inline hal_task_t\nvm_task_fork_current",
     "\n\t/* Reports the task, or none. */\n\treturn task;\n}\n\nstatic inline hal_task_t\nvm_task_fork_current",
     "a task's claim is never ended"),
    ("H7", H, "\t/* Claims what a task may take. */\n\tif (vm_phys_take(KERN_THREAD_HAL_PAGES + KERN_THREAD_HAL_WINDOW_PAGES,\n\t    VM_PHYS_FLOOR_KERNEL) != 0)\n\t\treturn NULL;\n\n\t/* Forks",
     "\t/* Forks",
     "a forked task is not claimed before the HAL call"),
    ("H8", H, "\tvm_phys_settle(KERN_THREAD_HAL_PAGES + KERN_THREAD_HAL_WINDOW_PAGES);\n\n\t/* Reports the task, or none. */\n\treturn task;\n}\n\n#endif",
     "\n\t/* Reports the task, or none. */\n\treturn task;\n}\n\n#endif",
     "a forked task's claim is never ended"),
    ("P14", P, "\tif (kern_in_interrupt())\n\t\treturn;\n",
     "",
     "a refusal inside an interrupt is written into the thread it interrupted"),
    ("P15", P, "\tif (!owed)\n\t\tHAL_FATAL(\"physical claim settled beyond what is in flight\");",
     "\t(void)owed;",
     "a settle of more than is in flight goes unnoticed in a debug build"),
    ("P16", P, "\tif (!owed)\n\t\tHAL_FATAL(\"physical claim cancelled beyond what is in flight\");",
     "\t(void)owed;",
     "a cancel of more than is in flight goes unnoticed in a debug build"),
    ("P17", P, "\towed = phys_book.inflight >= pages;\n\tvm_phys_book_settle",
     "\towed = 1;\n\tvm_phys_book_settle",
     "the settle's check of the claim is always satisfied"),
    ("H10", H, "#define KERN_THREAD_HAL_PAGES\t\t12U\n#define KERN_THREAD_HAL_WINDOW_PAGES\t7U",
     "#define KERN_THREAD_HAL_PAGES\t\t12U\n#define KERN_THREAD_HAL_WINDOW_PAGES\t5U",
     "arm64's window pages are the riscv64 ones"),
    ("H13", H, "#else\n#define KERN_THREAD_HAL_PAGES\t\t23U\n#define KERN_THREAD_HAL_WINDOW_PAGES\t7U",
     "#else\n#define KERN_THREAD_HAL_PAGES\t\t23U\n#define KERN_THREAD_HAL_WINDOW_PAGES\t1U",
     "the other machines' window pages are the x86_64 one"),
    ("P18", "src/kern/vm/vm-commit-logic.c", "if (taken_at_read >= book->base) {",
     "if (taken_at_read > book->base || (taken_at_read == book->base && exact_free < book->snapshot)) {",
     "a reading at the same count is kept only when it is the smaller one"),
    ("H11", H, "#elif defined(__aarch64__)\n",
     "#elif 0\n",
     "arm64 takes the default of the other machines"),
    ("H12", H, "#elif defined(__riscv) && defined(__LP64__)\n#define KERN_THREAD_HAL_PAGES\t\t12U\n#define KERN_THREAD_HAL_WINDOW_PAGES\t5U",
     "#elif defined(__riscv) && defined(__LP64__)\n#define KERN_THREAD_HAL_PAGES\t\t12U\n#define KERN_THREAD_HAL_WINDOW_PAGES\t1U",
     "riscv64's window pages are the x86_64 one"),
    ("H9", H, "#define VM_PHYS_MAP_PAGES\t(2U * VM_PHYS_PT_LEVELS)",
     "#define VM_PHYS_MAP_PAGES\tVM_PHYS_PT_LEVELS",
     "a map claims half of what the tables may take"),
    ("H14", H, "\t\tstatus = vm_phys_take(run->table_pages, VM_PHYS_FLOOR_KERNEL);\n\t\tif (status != 0)\n\t\t\treturn HAL_ERR_NOMEM;\n",
     "",
     "a run of maps is not claimed before the HAL call"),
    ("H15", H, "\t\trun->claimed = 1;\n",
     "",
     "a run of maps claims again for each page"),
    ("H16", H, "\tvm_phys_settle(run->table_pages);\n",
     "",
     "a run's claim is never ended"),
    ("H17", H, "#ifdef VM_SPACE_MAP_RUN_PER_PAGE\n\t/* A HAL that takes a record",
     "#ifdef VM_SPACE_MAP_RUN_PER_PAGE_NONE\n\t/* A HAL that takes a record",
     "a HAL that takes a record for each page shares the claim of the run"),
    ("H18", H, "\tif (size != KERN_PAGE_SIZE)\n\t\tHAL_FATAL(\"run of maps given more than one page\");\n",
     "",
     "a run's map of more than a page goes unnoticed in a debug build"),
    ("H19", H, "\tif (block != run->block)\n\t\tHAL_FATAL(\"run of maps leaves the block of its first map\");\n",
     "",
     "a run's map outside its block goes unnoticed in a debug build"),
    ("H20", H, "\tstatus = hal_space_map(space, address, paddr, size, attributes);\n\n\t/* Reports the HAL's answer. */\n\treturn status;\n#endif",
     "\tstatus = hal_space_map(space, address, paddr, size, attributes);\n\tif (status != HAL_OK)\n\t\trun->claimed = 0;\n\n\t/* Reports the HAL's answer. */\n\treturn status;\n#endif",
     "a HAL failure in a run drops the claim without ending it"),
    ("H21", H, "\tif (run->pages == 0)\n\t\trun->block = block;\n",
     "\trun->block = block;\n",
     "a run follows each map's block instead of its first"),
    ("H22", H, "#define VM_SPACE_MAP_RUN_SPAN\t(256U * 1024U)",
     "#define VM_SPACE_MAP_RUN_SPAN\t(2U * 1024U * 1024U)",
     "a run spans more than the 68040's leaf table"),
    ("H23", H, "#if defined(__sparc__) && !defined(VM_SPACE_MAP_RUN_PER_PAGE)",
     "#if 0 && !defined(VM_SPACE_MAP_RUN_PER_PAGE)",
     "sparcv9 shares the claim of a run"),
]

bad = 0
for ident, path, old, new, what in MUTATIONS:
    tree = os.path.join(work, ident)
    shutil.rmtree(tree, ignore_errors=True)
    os.makedirs(os.path.join(tree, "src/kern/vm"))
    os.makedirs(os.path.join(tree, "include/kern"))
    os.makedirs(os.path.join(tree, "tests"))
    for name in SOURCES:
        shutil.copy(os.path.join(root, name), os.path.join(tree, name))
    shutil.copy(os.path.join(root, "tests/vm-phys-take-host-test.c"),
                os.path.join(tree, "tests/vm-phys-take-host-test.c"))
    target = os.path.join(tree, path)
    text = open(target).read()
    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    open(target, "w").write(text.replace(old, new, 1))
    env = dict(os.environ, TREE=tree)
    run = subprocess.run(
        ["sh", os.path.join(root, "tests/vm-phys-take-host-test.sh"),
         os.path.join(tree, "work")],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        timeout=600)
    if run.returncode == 0:
        print("%s: SURVIVED -- %s" % (ident, what))
        bad += 1
    elif "BUILD FAILED" in run.stdout:
        print("%s: DID NOT BUILD -- %s" % (ident, what))
        bad += 1
    else:
        print("%s: KILLED -- %s" % (ident, what))
print("%d mutations, %d bad" % (len(MUTATIONS), bad))
sys.exit(1 if bad else 0)
PYEOF
