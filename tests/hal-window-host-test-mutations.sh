#!/bin/sh
# Mutation check of tests/hal-window-host-test.c.
#
#   sh tests/hal-window-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/dev/hal-window.c or
# src/kern/vm/commit.c; the test, built for the machine and the build kind
# named with the mutation, must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived, did not apply exactly once or did not build.  A mutation marked
# EQUIVALENT must instead PASS: it changes the code without changing what the
# code does, for the reason given.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/hal-window-mut}
mkdir -p "$WORK"
RES=$(clang -print-resource-dir)
exec /usr/bin/python3 - "$ROOT" "$WORK" "$RES" <<'PYEOF'
import concurrent.futures
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
resource = sys.argv[3]
W = "src/kern/dev/hal-window.c"
C = "src/kern/vm/commit.c"
SOURCES = (W, C, "src/kern/vm/phys.c", "src/kern/vm/vm-commit-logic.c",
           "src/kern/vm/vm-commit-logic.h", "include/kern/hal-window.h",
           "tests/hal-window-host-test.c")

# (id, file, text to find exactly once, replacement, what the mistake is,
#  machine, verify build (0 or 1), expected: "KILL" or "SAME")
MUTATIONS = [
    ("W1", W, "\t\t\t\tcount++;\n\t\t}\n\t}\n\n\t/* Succeeded: the tables the view may make. */",
     "\t\t\t\tcount += 2;\n\t\t}\n\t}\n\n\t/* Succeeded: the tables the view may make. */",
     "a key of a known window is counted twice", 1, 0, "KILL"),
    ("W2", W, "\t\tvm_commit_unpin(VM_COMMIT_PIN_HALFIX, (size_t)(ticket->pinned - kept));",
     "\t\t(void)kept;",
     "the share a call did not use stays pinned", 1, 0, "KILL"),
    ("W3", W, "\t\t\tbook->total++;\n\t\t\tcount++;",
     "\t\t\tbook->total++;",
     "a key is marked but the call is not counted to have made it", 1, 0, "KILL"),
    ("W4", W, "\tif (hal_status == HAL_OK) {\n\t\tif (shape->known) {",
     "\tif (1) {\n\t\tif (shape->known) {",
     "a call the HAL refused marks its keys", 1, 0, "KILL"),
    ("W5", W, "\t\t\tstart = address - (address % WINDOW_PAGE_SIZE);",
     "\t\t\tstart = address;",
     "the range of a view the HAL placed begins at the byte, not at its page", 1, 0, "KILL"),
    ("W6", W, "\tif (*last >= shape->keys[level])\n\t\t*last = shape->keys[level] - 1ULL;\n",
     "",
     "keys beyond the last one of a level are counted", 1, 0, "KILL"),
    ("W7", W, "\t\t} else if (address >= shape->base && address - shape->base < shape->span) {",
     "\t\t} else if (1) {",
     "the record of a view outside the window is kept", 1, 0, "KILL"),
    ("W8", W, "\t/* Works out what stays pinned:",
     "\tcommit_halfix_tables += made;\n\n\t/* Works out what stays pinned:",
     "the tables of the windows are added to the high-water mark of the tables the HAL fixes", 1, 0, "KILL"),
    ("W9", W, "error = vm_commit_pin(VM_COMMIT_PIN_HALFIX, (size_t)records);\n\t\tif (error != 0)\n\t\t\treturn ENOMEM;",
     "error = vm_commit_pin(VM_COMMIT_PIN_HALFIX, (size_t)(tables + records));\n\t\tif (error != 0)\n\t\t\treturn ENOMEM;",
     "a call before the start pins its tables too", 1, 0, "KILL"),
    ("W10", W, "\t\tif (error != 0)\n\t\t\treturn ENOMEM;\n\t\tticket->pinned = records;",
     "\t\tticket->pinned = records;",
     "a refused pin of the record before the start goes on", 1, 0, "KILL"),
    ("W11", W, "\tif (ticket->over && kept != 0U)",
     "\tif (kept != 0U)",
     "what stays is noted as forced whether or not the call went over", 1, 0, "KILL"),
    ("W12", W, "\t} else if (ticket->io) {",
     "\t} else if (0) {",
     "a call that holds an I/O token is refused like any other", 1, 0, "KILL"),
    ("W13", W, "\t\tif (ticket->pinned != 0U)\n\t\t\tvm_commit_unpin(VM_COMMIT_PIN_HALFIX, (size_t)ticket->pinned);\n\t\treturn;",
     "\t\treturn;",
     "a machine whose windows have no shape keeps what it counted", 4, 0, "KILL"),
    ("W14", W, "\t\t\tif (report->difference > (int64_t)made)",
     "\t\t\tif (0)",
     "a call that made more tables than counted is not said", 1, 1, "KILL"),
    ("W15", W, "\t    word == ticket->verify_word + WINDOW_VERIFY_GEN_ONE + 1ULL)",
     "\t    1)",
     "a call is compared though another call entered or left", 1, 1, "KILL"),
    ("W16", W, "\tif ((ticket->verify_word & WINDOW_VERIFY_ACTIVE_MASK) == 0ULL &&",
     "\tif (1 &&",
     "a call is compared though another was in progress when it entered", 1, 1, "KILL"),
    ("W17", W, "\t\t\t\tbook->failed_left++;",
     "\t\t\t\t(void)0;",
     "a refused call that left tables is not counted", 1, 1, "KILL"),
    ("W18", W, "\t\t\t\tbook->failed_lost++;",
     "\t\t\t\t(void)0;",
     "a refused call that lost memory is not counted", 1, 1, "KILL"),
    ("W19", W, "\telse if (generation_end != ticket->generation_begin)\n\t\toverlapped = 1;\n",
     "",
     "an attempt that began or ended during the call is not seen", 1, 0, "KILL"),
    ("W20", W, "\tif ((ticket->generation_begin & 1U) != 0U)\n\t\toverlapped = 1;\n\telse if",
     "\tif (0)\n\t\toverlapped = 1;\n\telse if",
     "an attempt that was reading when the call began is not seen", 1, 0, "KILL"),
    ("W21", W, "\telse if (initialized)\n\t\toverlapped = 1;\n",
     "",
     "books that started during the call are not seen", 1, 0, "KILL"),
    ("W22", W, "\t\tvm_commit_pin_forced(VM_COMMIT_PIN_HALFIX, (size_t)(kept - ticket->pinned));\n\t\treturn;",
     "\t\treturn;",
     "tables beyond the count are not counted at all", 1, 0, "KILL"),
    ("W23", W, "\t\tspans++;\n\t\troom",
     "\t\troom",
     "a view that straddles a boundary may touch one key more than its length spans", 1, 0, "KILL"),
    ("W24", W, "\t\tif (spans < room)\n\t\t\tcount += spans;",
     "\t\tif (1)\n\t\t\tcount += spans;",
     "the tables counted are not bounded by the keys not yet marked", 2, 0, "KILL"),
    ("W25", W, "\tvm_commit_unpin(VM_COMMIT_PIN_HALFIX, (size_t)shape->record_pages);",
     "\t(void)shape;",
     "the record of an unmapped view stays pinned", 1, 0, "KILL"),
    ("W26", W, "\tif (address < shape->base || address - shape->base >= shape->span)\n\t\treturn;\n\n\t/* Gives back the record",
     "\t/* Gives back the record",
     "the record of a view outside the window is given back, and again at every unmap", 1, 0, "KILL"),
    ("W27", W, "\tif (hal_status != HAL_OK)\n\t\treturn;\n\n\t/* A view outside",
     "\t/* A view outside",
     "the record of a view the HAL refused to remove is given back", 1, 0, "KILL"),
    ("W28", W, "\tbook->inflight -= ticket->tables;",
     "\t(void)book;",
     "the tables of a finished call stay in flight", 1, 0, "KILL"),
    ("W29", W, "\tvm_phys_settle((size_t)(ticket->tables + ticket->records));",
     "\t(void)ticket;",
     "the claim of physical memory is not settled", 1, 0, "KILL"),
    ("W30", W, "\tif (ticket->io)\n\t\tfloor = VM_PHYS_FLOOR_TOKEN;",
     "\t(void)floor;",
     "a call that holds a token is judged by the kernel floor", 1, 0, "KILL"),
    ("W31", W, "\t\t\tif (address - (address % WINDOW_PAGE_SIZE) == ticket->address - (ticket->address % WINDOW_PAGE_SIZE))\n",
     "\t\t\tif (1)\n",
     "a view of a known window is marked where it was asked for, wherever the HAL put it", 1, 0, "KILL"),
    ("W32", W, "\t\t\tif ((shape->bitmap[level][key / 64U] & (1ULL << (key % 64U))) != 0ULL)\n\t\t\t\tcontinue;\n",
     "",
     "a key already marked is marked and counted again", 1, 0, "KILL"),
    ("W33", W, "\t\tbook->inflight += tables;",
     "\t\t(void)book;",
     "the tables of a call in progress are not told to the audit", 1, 0, "KILL"),
    ("W34", W, "\t\tvm_commit_unpin(VM_COMMIT_PIN_HALFIX, (size_t)ticket->pinned);\n\t\tticket->pinned = 0;\n\t\treturn ENOMEM;",
     "\t\tticket->pinned = 0;\n\t\treturn ENOMEM;",
     "a call whose memory was refused stays pinned", 1, 0, "KILL"),
    ("W35", C, "vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &commit_limits,\n\t\t    anonymous, vm_pinned_total(&commit_pinned), 0,\n\t\t    pages, 0, &refused);",
     "vm_commit_limit_check(VM_COMMIT_ACTOR_USER, &commit_limits,\n\t\t    anonymous, vm_pinned_total(&commit_pinned), 0,\n\t\t    pages, 0, &refused);",
     "a token holder is judged as the user the thread works for", 1, 0, "KILL"),
    ("W36", C, "\tcommit_stats.forced_after_init++;\n\tcommit_lock_leave(enabled);\n}",
     "\tcommit_lock_leave(enabled);\n}",
     "the excess of a token holder is not noted", 1, 0, "KILL"),
    ("W37", W, "\tticket->generation_begin = vm_commit_init_generation();\n\tticket->before_start = !vm_commit_initialized();",
     "\tticket->before_start = !vm_commit_initialized();\n\tticket->generation_begin = vm_commit_init_generation();",
     "the generation is read after the flag instead of before it; the check of the books at the end of the call covers the gap, so nothing observable changes", 1, 0, "SAME"),
]
CFLAGS = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-ffreestanding",
          "-nostdinc", "-isystem", resource + "/include", "-DKERN_UAPI_NATIVE",
          "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
          "-ffunction-sections", "-fdata-sections",
          "-Wno-error=unused-parameter", "-Wno-error=unused-variable",
          "-Wno-error=unused-but-set-variable", "-Wno-error=unused-function"]


def run_one(mutation):
    ident, path, old, new, what, arch, verify, expected = mutation
    directory = os.path.join(work, ident)
    shutil.rmtree(directory, ignore_errors=True)
    for name in SOURCES:
        os.makedirs(os.path.dirname(os.path.join(directory, name)), exist_ok=True)
        shutil.copy(os.path.join(root, name), os.path.join(directory, name))
    target = os.path.join(directory, path)
    with open(target) as handle:
        text = handle.read()
    count = text.count(old)
    if count != 1:
        return ident, "NOT APPLIED (found %d times)" % count, what, False
    with open(target, "w") as handle:
        handle.write(text.replace(old, new, 1))
    binary = os.path.join(directory, "test")
    flags = ["-DKERN_HAL_WINDOW_ARCH=%d" % arch]
    if verify:
        flags.append("-DCONFIG_VM_COMMIT_VERIFY=1")
    build = subprocess.run(
        ["clang"] + CFLAGS + flags + ["-I" + os.path.join(directory, "include"),
                                      "-I" + os.path.join(directory, "src"),
                                      "-I" + os.path.join(root, "include"),
                                      "-I" + os.path.join(root, "include/libc"),
                                      "-I" + os.path.join(root, "src"),
                                      os.path.join(directory, "tests/hal-window-host-test.c"),
                                      "-Wl,--gc-sections", "-o", binary],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if build.returncode != 0:
        return ident, "DID NOT BUILD", what + "\n" + build.stdout[:600], False
    try:
        run = subprocess.run([binary], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return ident, "KILLED (timeout)", what, expected == "KILL"
    if expected == "SAME":
        if run.returncode == 0:
            return ident, "EQUIVALENT (passes, as it should)", what, True
        return ident, "NOT EQUIVALENT", what, False
    if run.returncode == 0:
        return ident, "SURVIVED", what, False
    first = next((line for line in run.stdout.splitlines() if line.startswith("FAIL")), "exit %d" % run.returncode)
    return ident, "KILLED (%s)" % first, what, True


good = 0
bad = 0
jobs = int(os.environ.get("MUTATION_JOBS", "2"))
with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
    for ident, state, what, ok in pool.map(run_one, MUTATIONS):
        print("%s: %s -- %s" % (ident, state, what), flush=True)
        if ok:
            good += 1
        else:
            bad += 1
print("%d checks, %d as expected, %d not" % (good + bad, good, bad))
sys.exit(1 if bad else 0)
PYEOF
