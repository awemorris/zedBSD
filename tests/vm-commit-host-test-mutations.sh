#!/bin/sh
# Mutation check of tests/vm-commit-host-test.c.
#
#   sh tests/vm-commit-host-test-mutations.sh [WORKDIR]
#
# The copies are made in new directories under WORKDIR (default: a new
# directory under TMPDIR, or build/tmp); nothing is removed.
#
# Each mutation changes one thing in a copy of src/kern/vm/commit.c,
# phys.c or vm-commit-logic.c; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived, did not apply exactly once or did not build.  Also
# checks that the page-out worker does not insist on the books being started.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
BASE=${TMPDIR:-$ROOT/build/tmp}
mkdir -p "$BASE"
WORK=${1:-$(mktemp -d "$BASE/vm-commit-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
RES=$(clang -print-resource-dir)
exec /usr/bin/python3 - "$ROOT" "$WORK" "$RES" <<'PYEOF'
import concurrent.futures
import os
import shutil
import tempfile
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
resource = sys.argv[3]
C = "src/kern/vm/commit.c"
P = "src/kern/vm/phys.c"
L = "src/kern/vm/vm-commit-logic.c"
H = "src/kern/vm/vm-commit-logic.h"
SOURCES = (C, P, L, H)

# (id, file, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("M1", C, "vm_pinned_total(&commit_pinned), candidate.t_limit)) {",
     "0, candidate.t_limit)) {",
     "the swap may shrink below the pinned memory"),
    ("M2", C, "\tcommit_r0_pages += kernel_before < kernel_after ? kernel_before : kernel_after;\n",
     "",
     "the start does not add what the kernel counted for itself"),
    ("M3", C, 'HAL_FATAL("VM pinned accounting underflow");',
     "(void)0;",
     "an unpin of more than the kind holds is not caught"),
    ("M4", C, "\treturn VM_COMMIT_ACTOR_USER;\n}",
     "\treturn VM_COMMIT_ACTOR_PRIV;\n}",
     "everyone is the superuser"),
    ("M5", P, "return floor > minimum ? floor : minimum;",
     "return minimum;",
     "the frame floor is cached as the old reserve"),
    ("M5b", P, "return floor > minimum ? floor : minimum;",
     "return floor;",
     "the frame floor replaces the old reserve instead of raising it"),
    ("M6", C, "log = !commit_stall_logged ||\n\t    now - commit_stall_log_ms >= VM_STALL_LOG_INTERVAL_MS;",
     "log = 1;",
     "a stall is logged every time"),
    ("M7", C, "\tif (refused)\n\t\tcommit_stats.user_refused++;\n\tif (answer != VM_COMMIT_CHECK_OK) {",
     "\tif (answer != VM_COMMIT_CHECK_OK) {",
     "a refusal by the reserve is not counted"),
    ("M8", C, "\t\t\tcommit_stats.meta_overrun++;\n",
     "\t\t\t(void)0;\n",
     "a slab beyond the reservation is not noted"),
    ("M9", C, "\tif (commit_started())\n\t\tcommit_stats.forced_after_init++;",
     "\tcommit_stats.forced_after_init++;",
     "what is counted before the start is noted as forced"),
    ("M10", C, "} else if (commit_stats.swap_pages != swap_pages) {",
     "} else if (0) {",
     "the start does not compare the seeded swap with the backend"),
    ("M11", C, "if (thread->proc == &process0)",
     "if (0)",
     "a kernel thread is an ordinary user"),
    ("M12", C, "if (thread->cred != NULL && cred_is_superuser(thread->cred))",
     "if (0)",
     "the superuser's system call is an ordinary user"),
    ("M13", C, "\tif (thread == NULL)\n\t\treturn VM_COMMIT_ACTOR_PRIV;\n\n\t/* A handler",
     "\tif (thread == NULL)\n\t\treturn VM_COMMIT_ACTOR_USER;\n\n\t/* A handler",
     "the early boot is an ordinary user"),
    ("M14", C, "if (tables <= commit_halfix_tables) {",
     "if (0) {",
     "a mark that is not higher counts tables"),
    ("M13b", C, "if (kern_in_interrupt())",
     "if (0)",
     "a handler of an interrupt that interrupted a user is an ordinary user"),
    ("M13c", C, "output->irq_trampoline_records = kern_irq_trampoline_records();",
     "output->irq_trampoline_records = kern_irq_depth_switches();",
     "the trampoline records are read from the wrong count"),
    ("M13d", C, "output->irq_depth_switches = kern_irq_depth_switches();",
     "",
     "the depth switches are not published"),
    ("M15", C, "commit_meta_slots[pool] -= slots;\n\t\tafter = commit_meta_pool_charge(pool);\n\t\tif (before > after)",
     "commit_meta_slots[pool] -= slots;\n\t\tafter = commit_meta_pool_charge(pool);\n\t\tif (0)",
     "the slabs of a reservation given back stay counted"),
    ("M16", C, "log = (meta_bad || forced_bad || tables_bad) &&\n\t    (!commit_audit_logged ||\n\t    now - commit_audit_log_ms >= VM_AUDIT_LOG_INTERVAL_MS);",
     "log = (meta_bad || forced_bad || tables_bad);",
     "the audit logs every time"),
    ("M17", C, "\t    add_pinned, share, &refused);",
     "\t    0, share, &refused);",
     "a pin is checked as if it added nothing"),
    ("M18", C, "anonymous, vm_pinned_total(&commit_pinned), pages, 0,",
     "anonymous, 0, pages, 0,",
     "an anonymous reservation does not see the pinned memory"),
    ("M19", C, "failed = vm_pinned_sub(&commit_pinned, (enum vm_pinned_kind)kind, pages);",
     "failed = 0;",
     "an unpin gives nothing back"),
    ("M20", C, "\tif (!commit_started()) {\n\t\tvm_pinned_add(&commit_pinned, (enum vm_pinned_kind)kind, pages);\n\t\tcommit_lock_leave(enabled);\n\t\treturn 0;\n\t}\n",
     "",
     "a pin before the start is checked against limits that do not exist"),
    ("M21", C, "pages > thread->vm_pin_spare)",
     "pages > thread->vm_pin_spare + 100)",
     "the pin reserve can be overdrawn"),
    ("M22", C, "||\n\t    thread->vm_pin_spare + pages > VM_COMMIT_PIN_THREAD_PAGES)",
     ")",
     "the pin reserve can be overfilled"),
    ("M23", C, "if (pages > anonymous) {",
     "if (0) {",
     "a release of more than was reserved is not caught"),
    ("M24", C, "if (commit_stats.swap_pages != expected_pages) {",
     "if (0) {",
     "a resize from a stale capacity is accepted"),
    ("M25", C, "\toutput->floor_frame_pages = vm_free_min_pages();\n",
     "",
     "the statistics do not report the frame floor"),
    ("M26", C, "commit_ram_pages = (uint64_t)memory.physical_total / VM_COMMIT_PAGE_SIZE;",
     "commit_ram_pages = 0;",
     "the start does not know the RAM"),
    ("M27", C, "commit_rres_pages = floors.rres;",
     "commit_rres_pages = 0;",
     "the reserve is dropped"),
    ("M27b", C, "commit_rres_pages = floors.rres;",
     "commit_rres_pages = 64U;",
     "the old reserve of 64 pages stays in place of the one worked out from the floors"),
    ("M27c", C, "commit_rres_pages = floors.rres;",
     "commit_rres_pages = floors.rres + 64U;",
     "the old reserve of 64 pages is added to the one worked out from the floors"),
    ("M50", C, "\tvm_phys_floor_frame_set((size_t)floors.lf);\n",
     "",
     "the start does not publish the frame floor"),
    ("M51", C, "\tvm_phys_floor_kernel_set((size_t)floors.lk);\n",
     "",
     "the start does not publish the kernel floor"),
    ("M52", C, "\tvm_phys_floor_kernel_set((size_t)floors.lk);\n",
     "\tvm_phys_floor_kernel_set((size_t)floors.lf);\n",
     "the kernel floor is the frame floor"),
    ("M28", C, "\t\treturn EBUSY;",
     "\t\treturn 0;",
     "a second start is accepted"),
    ("M29", C, "if (waited_ms < VM_STALL_REPORT_MS)",
     "if (0)",
     "a short wait is a stall"),
    ("M30", C, "\tcommit_stats.stalls++;\n",
     "",
     "a stall is not counted"),
    ("M31", C, "\tatomic_store_release(&commit_lock, 0U);\n\n\t/* Turns",
     "\t/* Turns",
     "the lock is never released"),
    ("M32", C, "\tif (enabled)\n\t\thal_irq_enable();",
     "",
     "interrupts are not turned back on"),
    ("M33", C, "\tVM_META_PAGE_PER_SLAB,\n\tVM_META_PRIVATE_PER_SLAB,",
     "\tVM_META_PAGE_PER_SLAB,\n\tVM_META_PAGE_PER_SLAB,",
     "a pool is charged at another pool's slab size"),
    ("M34", C, "\t\tcommit_meta_slots[pool] -= slots;\n\t\tcommit_lock_leave(enabled);\n\t\treturn ENOMEM;",
     "\t\tcommit_lock_leave(enabled);\n\t\treturn ENOMEM;",
     "a refused reservation stays reserved"),
    ("M35", C, "VM_PT_PAGES_PER_TABLE + commit_halfix_tables + window_allowed;",
     "VM_PT_PAGES_PER_TABLE + window_allowed;",
     "the audit does not allow the window's tables"),
    ("M36", C, "memory.page_table_count - commit_page_table_base : 0;",
     "memory.page_table_count : 0;",
     "the audit does not subtract the tables of the start"),
    ("M37", C, "\tcommit_page_table_base = memory.page_table_count;\n",
     "",
     "the start does not record the tables it found"),
    ("M38", C, "\tif (after > before)\n\t\tvm_pinned_add(&commit_pinned, VM_PINNED_META, after - before);",
     "",
     "a reservation of slots is not counted as META"),
    ("M39", C, "commit_stats.limit_pages = commit_limits.t_limit;",
     "commit_stats.limit_pages = commit_limits.p_limit;",
     "the limit published is the pinned limit"),
    ("M40", L, "\treturn vm_logic_sub(limit, taken);",
     "\treturn vm_logic_sub(limit, vm_logic_add(anon, pinned));",
     "what is available forgets the superuser's reserve"),
    ("M41", L, "\ttaken = vm_logic_add(vm_logic_add(anon, pinned), root_reserve);",
     "\ttaken = vm_logic_add(anon, root_reserve);",
     "what is available forgets the pinned memory"),
    ("M42", C, "\tcommit_halfix_tables = tables;\n",
     "",
     "the high-water mark does not rise"),
    ("M43", C, "\t\tcommit_stats.limit_pages = limit;\n\t\tcommit_swap_seeded = 1;",
     "\t\tcommit_swap_seeded = 1;",
     "a swap resize before the start does not show in the limit"),
    ("M44", C, "kernel_before < kernel_after ? kernel_before : kernel_after;",
     "kernel_after;",
     "the start counts the kernel's pages as they were after the memory was read"),
    ("M45", C, "kernel_before < kernel_after ? kernel_before : kernel_after;",
     "kernel_before;",
     "the start counts the kernel's pages as they were before the memory was read"),
    ("M46", C, "kernel_before < kernel_after ? kernel_before : kernel_after;",
     "kernel_before > kernel_after ? kernel_before : kernel_after;",
     "the start counts the larger of the kernel's pages and so one page twice"),
    ("M47", C, "vm_pinned_total(&commit_pinned), candidate.t_limit)) {",
     "vm_pinned_total(&commit_pinned), limit)) {",
     "the swap is judged by the plain sum, not by the limit the derivation gives"),
    ("M48", C, "\tenabled = commit_lock_enter();\n\twindow_allowed = window_inflight;",
     "\tenabled = commit_lock_enter();\n\tnow = commit_now_ms();\n\twindow_allowed = window_inflight;",
     "the audit reads the clock inside the lock"),
    ("M49", C, "(uint64_t)VM_OBJECT_PAGE_SLAB_CAPACITY(VM_COMMIT_PAGE_SIZE)",
     "1U",
     "the object pool is charged a slab per descriptor"),
    ("M73", C, "\tcommit_page_table_base = memory.page_table_count;\n",
     "\tcommit_page_table_base = memory.page_table_count;\n\tcommit_window_tables_base = window_total;\n",
     "an attempt that fails keeps its window tables as the base"),
    ("M74", C, "\twindow_allowed = window_inflight;",
     "\twindow_allowed = 0;",
     "the audit does not allow the tables of calls in flight"),
    ("M75", C, "\tif (window_total > commit_window_tables_base)\n",
     "\tif (1)\n",
     "the audit takes a total below the base as a huge increase"),
    ("M53", C, "\tcommit_window_tables_base = window_total;\n\n\t/* Publishes the floors",
     "\n\t/* Publishes the floors",
     "the start does not keep the window tables it found"),
    ("M54", C, "previous = atomic_u64_fetch_add_release(&commit_init_generation, 1U);",
     "previous = 0;",
     "the start does not open the generation"),
    ("M55", C, "\t(void)atomic_u64_fetch_add_release(&commit_init_generation, 1U);\n",
     "",
     "the start does not close the generation"),
    ("M56", C, "\thal_mb();\n",
     "",
     "no barrier between opening the generation and the reads"),
    ("M57", C, "\tkern_hal_window_tables(&window_total, &window_inflight);\n\n\t/* Reads the memory and starts the books if it can. */\n\terror = commit_init_attempt(window_total);",
     "\terror = commit_init_attempt(0);\n\tkern_hal_window_tables(&window_total, &window_inflight);",
     "the start reads the window tables after the memory"),
    ("M58", C, "vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &commit_limits,\n\t\t    anonymous, vm_pinned_total(&commit_pinned), 0,\n\t\t    pages, 0, &refused);",
     "vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &commit_limits,\n\t\t    anonymous, vm_pinned_total(&commit_pinned), 0,\n\t\t    pages, 0, &refused);",
     "the pin that cannot be refused asks as an ordinary user"),
    ("M59", C, "\t\tif (answer != VM_COMMIT_CHECK_OK)\n\t\t\tover = 1;",
     "",
     "the pin that cannot be refused never reports that it went over"),
    ("M60", C, "\tvm_pinned_add(&commit_pinned, (enum vm_pinned_kind)kind, pages);\n\tcommit_lock_leave(enabled);\n\n\t/* Reports whether",
     "\tvm_pinned_add(&commit_pinned, (enum vm_pinned_kind)kind, pages);\n\tif (over)\n\t\tcommit_stats.forced_after_init++;\n\tcommit_lock_leave(enabled);\n\n\t/* Reports whether",
     "the pin notes the excess itself, though the caller notes only what it keeps"),
    ("M61", C, "\tcommit_stats.forced_after_init++;\n\tcommit_lock_leave(enabled);\n}",
     "\tcommit_lock_leave(enabled);\n}",
     "the note of the excess does nothing"),
    ("M62", C, "\tif ((previous & 1U) != 0U)\n\t\tHAL_FATAL(\"VM commit attempts to start overlap\");",
     "",
     "an attempt that begins while another reads is not caught"),
    ("C1", C, "\tif (!exempt) {\n\t\tif (locked > half)",
     "\tif (0) {\n\t\tif (locked > half)",
     "a lock is not held to half of the pinned limit"),
    ("C2", C, "else if (pages > half - locked)",
     "else if (pages >= half - locked)",
     "a lock of exactly half of the pinned limit is refused"),
    ("C3", C, "\tif (!exempt) {\n\t\tif (locked > half)",
     "\tif (1) {\n\t\tif (locked > half)",
     "an exempt lock is held to half of the pinned limit too"),
    ("C4", C, "\tactor = VM_COMMIT_ACTOR_USER;\n\tif (exempt)\n\t\tactor = VM_COMMIT_ACTOR_PRIV;\n",
     "\tactor = vm_commit_actor();\n",
     "the thread that asks decides instead of the caller"),
    ("C5", C, "return commit_stats.used_pages - commit_stats.lock_anon_pages;",
     "return commit_stats.used_pages;",
     "the locked anonymous pages count twice against T"),
    ("C6", C, "\tif (!failed)\n\t\tcommit_stats.lock_anon_pages -= anon;\n",
     "",
     "an unlock does not give the anonymous part back"),
    ("C7", C, "if (pages > anonymous) {",
     "if (pages > commit_stats.used_pages) {",
     "a release takes the locked pages' commit"),
    ("C8", C, "\t\tanonymous = commit_anon_locked(enabled);\n\t\tif (!vm_commit_total_fits(",
     "\t\tanonymous = commit_stats.used_pages;\n\t\tif (!vm_commit_total_fits(",
     "a swap resize counts the locked anonymous pages twice"),
    ("C9", C, "if (anon > pages || anon > commit_stats.lock_anon_pages)",
     "if (anon > commit_stats.lock_anon_pages)",
     "an unlock of more anonymous pages than pages passes"),
    ("C10", C, "else if (pages > locked || commit_stats.lock_anon_pages - anon > locked - pages)",
     "else if (pages > locked)",
     "an unlock may leave more anonymous pages than locked ones"),
    ("K7", C, "\tshare = vm_commit_pin_share(&commit_limits, pages);",
     "\tshare = 0;",
     "a large pin is not held to the line of user memory"),
    ("K8", C, "\toutput->kernel_share_pages = commit_limits.kernel_share;\n",
     "",
     "the statistics do not carry the kernel's share"),
]
VERIFY_IDS = ("M62",)

CFLAGS = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-ffreestanding",
          "-nostdinc", "-isystem", resource + "/include", "-DKERN_UAPI_NATIVE",
          "-fsanitize=address,undefined", "-ffunction-sections", "-fdata-sections",
          "-Wno-error=unused-parameter", "-Wno-error=unused-variable",
          "-Wno-error=unused-but-set-variable", "-Wno-error=unused-function"]


def run_one(mutation):
    ident, path, old, new, what = mutation
    directory = tempfile.mkdtemp(prefix=ident + "-", dir=work)
    os.makedirs(os.path.join(directory, "src/kern/vm"))
    os.makedirs(os.path.join(directory, "tests"))
    for name in SOURCES:
        shutil.copy(os.path.join(root, name), os.path.join(directory, name))
    shutil.copy(os.path.join(root, "tests/vm-commit-host-test.c"),
                os.path.join(directory, "tests/vm-commit-host-test.c"))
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
        ["clang"] + CFLAGS + (["-DCONFIG_VM_COMMIT_VERIFY=1"] if ident in VERIFY_IDS else []) + ["-I" + os.path.join(root, "include"),
                              "-I" + os.path.join(root, "include/libc"),
                              "-I" + os.path.join(root, "src"),
                              os.path.join(directory, "tests/vm-commit-host-test.c"),
                              "-Wl,--gc-sections", "-o", binary],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if build.returncode != 0:
        return ident, "DID NOT BUILD", what + "\n" + build.stdout[:600], False
    try:
        run = subprocess.run([binary], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, timeout=20)
    except subprocess.TimeoutExpired:
        return ident, "KILLED (timeout)", what, True
    if run.returncode == 0:
        return ident, "SURVIVED", what, False
    first = next((line for line in run.stdout.splitlines() if line.startswith("FAIL")), "exit %d" % run.returncode)
    return ident, "KILLED (%s)" % first, what, True


good = 0
bad = 0
jobs = int(os.environ.get("MUTATION_JOBS", "2"))
with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
    for ident, state, what, ok in pool.map(run_one, MUTATIONS):
        print("%s: %s -- %s" % (ident, state, what))
        if ok:
            good += 1
        else:
            bad += 1

# The page-out worker is made by the first kick, which can come before the
# books start, so it must not insist on them.
with open(os.path.join(root, "src/kern/vm/pageout.c")) as handle:
    pageout = handle.read()
if "vm_commit_initialized" not in pageout:
    print("boot order: the worker does not insist on the books being started")
    good += 1
else:
    print("boot order: the worker asserts on the books, which a kick before the start would panic")
    bad += 1

print("%d checks, %d killed, %d not killed" % (good + bad, good, bad))
sys.exit(1 if bad else 0)
PYEOF
