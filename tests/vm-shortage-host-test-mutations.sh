#!/bin/sh
# Mutation check of tests/vm-shortage-host-test.c, and of the can-store case
# of tests/swap-header-host-test.c.
#
#   sh tests/vm-shortage-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of a kernel source; the test must
# FAIL for it.  A copy without a change is run first and must PASS.  MUTANTS
# names the mutations to run (default: all).  Prints `ID: KILLED` or
# `ID: SURVIVED` and exits 1 if the unchanged copy failed, or any mutation
# survived, did not build or did not apply exactly once.
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-shortage-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = os.path.abspath(sys.argv[2])
PAGEOUT = "src/kern/vm/pageout.c"
SWAP = "src/kern/vm/swap.c"

# (id, file, [(text to find exactly once, replacement)], what the mistake is)
MUTATIONS = [
    ("S1", PAGEOUT,
     [("expired = slept && waited >= limit;", "expired = slept && waited >= limit && 0;")],
     "the time limit is not looked at"),
    ("S2", PAGEOUT,
     [("if (killed || thread->terminate_requested)\n\t\t\treturn ENOMEM;\n\t}\n\n\t/* Times",
       "if ((killed || thread->terminate_requested) && 0)\n\t\t\treturn ENOMEM;\n\t}\n\n\t/* Times"),
      ("if (killed || thread->terminate_requested)\n\t\t\treturn ENOMEM;\n\t}\n\n\t/* Succeeded",
       "if ((killed || thread->terminate_requested) && 0)\n\t\t\treturn ENOMEM;\n\t}\n\n\t/* Succeeded")],
     "a kill and a retirement are not looked at"),
    ("S3", PAGEOUT,
     [("if (free_pages >= target)\n\t\tqueue = &retry_waitq;",
       "if (free_pages >= target && 0)\n\t\tqueue = &retry_waitq;")],
     "a wait with free memory to spare sleeps on the worker's queue"),
    ("S4", PAGEOUT,
     [("if (thread->vm_fault_active != 0)", "if (thread->vm_fault_active != 0 && 0)")],
     "a wait inside a fault sleeps"),
    ("W1", SWAP,
     [("if (source->state == SWAP_SOURCE_STATE_ACTIVE &&\n\t\t\t    source->free_slots != 0) {",
       "if (source->free_slots != 0) {")],
     "a source that is not active counts as room for a page"),
    ("E1", PAGEOUT,
     [("exiting = thread->vm_exit_deadline != 0;\n\tif (!exiting) {",
       "exiting = thread->vm_exit_deadline != 0;\n\tif (!exiting || 1) {"),
      ("/* A thread killed or retired while it slept stops here. */\n\tif (!exiting) {",
       "/* A thread killed or retired while it slept stops here. */\n\tif (!exiting || 1) {")],
     "a kill stops an ending thread"),
    ("E2", PAGEOUT,
     [("thread->vm_exit_deadline = process->robust_deadline;",
       "thread->vm_exit_deadline = now + limit;")],
     "each thread of a process takes a deadline of its own"),
    ("E3", PAGEOUT,
     [("if (slept)\n\t\t\tvm_commit_stall_note(",
       "if (slept || 1)\n\t\t\tvm_commit_stall_note(")],
     "a stall is reported for a caller that never slept"),
    ("T1", PAGEOUT,
     [("counted = 1;\n\twaited", "counted = 0;\n\twaited")],
     "a system call counts the time since each first try"),
    ("T2", PAGEOUT,
     [("thread->proc != &process0)", "thread->proc != NULL)")],
     "a kernel thread's waits add up for ever"),
    ("T3", PAGEOUT,
     [("(flags & WAITQ_INTERRUPTIBLE) == 0 &&", "")],
     "a fault of an instruction is cut by what a call slept"),
    ("T4", PAGEOUT,
     [("ticks = 1;\n", "ticks = 0;\n")],
     "a wait woken at once costs nothing"),
    ("T5", PAGEOUT,
     [("expired = slept && waited >= limit;", "expired = waited >= limit;")],
     "an operation is refused without having slept"),
]


def build_and_run(ident, tree):
    """Builds and runs the test the mutated file belongs to; reports the output."""
    res = subprocess.run(["clang", "-print-resource-dir"], stdout=subprocess.PIPE,
                         text=True, check=True).stdout.strip()
    if tree[1] == SWAP:
        binary = os.path.join(tree[0], "swap-header-test")
        command = ["clang", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                   "-ffunction-sections", "-fdata-sections",
                   "-I" + os.path.join(root, "include"), "-I" + os.path.join(root, "src"),
                   "-I" + os.path.join(root, "src/kern/vm"), "-I" + root,
                   "-DHAL_ARCH_AMD64", "-DHAL_BOARD_PCAT", "-DKERN_USER_ABI_LP64",
                   "-DO_EXEC=0x0003", "-D_POSIX_C_SOURCE=200809L", "-include", "time.h",
                   "-fsanitize=address,undefined",
                   '-DSWAP_TEST_SOURCE="%s"' % os.path.join(tree[0], SWAP),
                   os.path.join(root, "tests/swap-header-host-test.c"),
                   "-Wl,--gc-sections", "-o", binary]
    else:
        binary = os.path.join(tree[0], "vm-shortage-test")
        command = ["clang", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                   "-ffreestanding", "-nostdinc", "-isystem", res + "/include",
                   "-DKERN_UAPI_NATIVE", "-fsanitize=address,undefined",
                   "-fno-sanitize-recover=all", "-ffunction-sections", "-fdata-sections",
                   "-I" + os.path.join(root, "include"),
                   "-I" + os.path.join(root, "include/libc"),
                   "-I" + os.path.join(root, "src"),
                   "-I" + os.path.join(root, "src/kern/vm"),
                   '-DVM_SHORTAGE_TEST_SOURCE="%s"' % os.path.join(tree[0], PAGEOUT),
                   os.path.join(root, "tests/vm-shortage-host-test.c"),
                   "-Wl,--gc-sections", "-o", binary]
    built = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, timeout=600)
    if built.returncode != 0:
        return None, built.stdout
    run = subprocess.run([binary], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         text=True, timeout=120)
    return run.returncode, run.stdout


def make_tree(ident, name, changes):
    """Writes a copy of one source with the changes; reports the tree or why not."""
    tree = os.path.join(work, ident)
    os.makedirs(os.path.join(tree, os.path.dirname(name)), exist_ok=True)
    with open(os.path.join(root, name)) as stream:
        text = stream.read()
    for old, new in changes:
        count = text.count(old)
        if count != 1:
            return None, "found %d times" % count
        text = text.replace(old, new, 1)
    with open(os.path.join(tree, name), "w") as stream:
        stream.write(text)
    return tree, None


bad = 0
wanted = os.environ.get("MUTANTS", "").split()
chosen = [entry for entry in MUTATIONS if not wanted or entry[0] in wanted]

# The unchanged sources must pass, or a FAIL below says nothing.
for name in sorted(set(entry[1] for entry in chosen)):
    ident = "M0-" + os.path.basename(name)
    tree, why = make_tree(ident, name, [])
    status, output = build_and_run(ident, (tree, name))
    if status != 0:
        print("%s: the unchanged copy did not pass\n%s" % (ident, output))
        sys.exit(1)
    print("%s: PASS (unchanged)" % ident)

for ident, name, changes, what in chosen:
    tree, why = make_tree(ident, name, changes)
    if tree is None:
        print("%s: NOT APPLIED (%s) -- %s" % (ident, why, what))
        bad += 1
        continue
    status, output = build_and_run(ident, (tree, name))
    if status is None:
        print("%s: DID NOT BUILD -- %s\n%s" % (ident, what, output))
        bad += 1
    elif status == 0:
        print("%s: SURVIVED -- %s" % (ident, what))
        bad += 1
    else:
        print("%s: KILLED -- %s" % (ident, what))

print("%d of %d mutations killed" % (len(chosen) - bad, len(chosen)))
sys.exit(1 if bad else 0)
PYEOF
