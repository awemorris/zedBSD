#!/bin/sh
# Mutation check of tests/private-page-claim-host-test.c.
#
#   sh tests/private-page-claim-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# src/kern/vm/private-page-logic.h; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived, did not apply exactly once or did not build.
# Each mutation is built with -Werror, once for 64 bit and once with -m32.
#
# Swapping the order of the OWN and PIN decisions alone is an equivalent
# mutation: OWN needs no pins and PIN needs pins, so no input satisfies
# both.  M6 therefore swaps the order and also drops the pin test of PIN,
# which is the mistake the order would hide.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/private-page-claim-mut}
mkdir -p "$WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import concurrent.futures
import os
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
H = "src/kern/vm/private-page-logic.h"

OWN_BLOCK = (
    "\tif (busy == 0 &&\n"
    "\t    active_operations == 0 &&\n"
    "\t    pin_count == 0)\n"
    "\t\treturn VM_PRIVATE_CLAIM_OWN;\n")
PIN_BLOCK = (
    "\tif (busy == 0 &&\n"
    "\t    active_operations == 0 &&\n"
    "\t    pin_count != 0 &&\n"
    "\t    resident != 0)\n"
    "\t\treturn VM_PRIVATE_CLAIM_PIN;\n")

# (id, file, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("M1", H, "\t    active_operations == 0 &&\n\t    pin_count == 0)\n\t\treturn VM_PRIVATE_CLAIM_OWN;",
     "\t    active_operations == 0)\n\t\treturn VM_PRIVATE_CLAIM_OWN;",
     "OWN is taken while pins are held"),
    ("M1b", H, "\tif (busy == 0 &&\n\t    active_operations == 0 &&\n\t    pin_count == 0)",
     "\tif (active_operations == 0 &&\n\t    pin_count == 0)",
     "OWN is taken while another owner holds the page"),
    ("M1c", H, "\tif (busy == 0 &&\n\t    active_operations == 0 &&\n\t    pin_count == 0)",
     "\tif (busy == 0 &&\n\t    pin_count == 0)",
     "OWN is taken while an operation runs"),
    ("M2", H, "\tif (busy == 0 &&\n\t    active_operations == 0 &&\n\t    pin_count != 0 &&",
     "\tif (active_operations == 0 &&\n\t    pin_count != 0 &&",
     "PIN is taken while another owner holds the page"),
    ("M3", H, "\t    active_operations == 0 &&\n\t    pin_count != 0 &&",
     "\t    pin_count != 0 &&",
     "PIN is taken while an operation runs"),
    ("M4", H, "\t    pin_count != 0 &&\n\t    resident != 0)",
     "\t    pin_count != 0 &&\n\t    resident >= 0)",
     "PIN is taken for a page with no frame"),
    ("M5", H, "\t    pin_count == 0)\n\t\treturn VM_PRIVATE_CLAIM_OWN;",
     "\t    pin_count == 0 &&\n\t    resident != 0)\n\t\treturn VM_PRIVATE_CLAIM_OWN;",
     "a swapped-out page cannot be owned, so it can never be brought back"),
    ("M6", H, OWN_BLOCK + "\n\t/* Joins the pins on a page that has a frame to keep in place. */\n" + PIN_BLOCK,
     "\tif (busy == 0 &&\n\t    active_operations == 0 &&\n\t    resident != 0)\n\t\treturn VM_PRIVATE_CLAIM_PIN;\n\n"
     "\t/* Joins the pins on a page that has a frame to keep in place. */\n" + OWN_BLOCK,
     "PIN is decided first and without its pin test, so an idle resident page is pinned"),
    ("M7", H, "\t    pin_count != 0 &&\n\t    resident != 0)",
     "\t    pin_count > 1 &&\n\t    resident != 0)",
     "a single pin is not joined"),
    ("M8", H, "\t    resident != 0)\n\t\treturn VM_PRIVATE_CLAIM_PIN;",
     "\t    resident != 0)\n\t\treturn VM_PRIVATE_CLAIM_WAIT;",
     "PIN is never answered"),
    ("M9", H, "\t    resident != 0)\n\t\treturn VM_PRIVATE_CLAIM_PIN;",
     "\t    resident != 0)\n\t\treturn VM_PRIVATE_CLAIM_OWN;",
     "a pinned page is answered OWN"),
    ("M10", H, "\t    pin_count == 0)\n\t\treturn VM_PRIVATE_CLAIM_OWN;",
     "\t    pin_count == 0)\n\t\treturn VM_PRIVATE_CLAIM_PIN;",
     "an idle page is answered PIN"),
    ("M11", H, "\treturn VM_PRIVATE_CLAIM_WAIT;\n}",
     "\treturn VM_PRIVATE_CLAIM_OWN;\n}",
     "every other state is answered OWN"),
]

CFLAGS = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined"]

# Every mutation is built and run twice: 64 bit and -m32.
MODES = [("", []), ("-m32", ["-m32"])]
TEST = "tests/private-page-claim-host-test.c"


def run_one(job):
    mutation, mode, mode_flags = job
    ident, path, old, new, what = mutation
    directory = os.path.join(work, ident + mode)
    os.makedirs(os.path.join(directory, "src/kern/vm"), exist_ok=True)
    os.makedirs(os.path.join(directory, "tests"), exist_ok=True)
    with open(os.path.join(root, H)) as handle:
        text = handle.read()
    with open(os.path.join(root, TEST)) as handle:
        test_text = handle.read()
    with open(os.path.join(directory, TEST), "w") as handle:
        handle.write(test_text)
    count = text.count(old)
    if count != 1:
        return ident, "NOT APPLIED (found %d times)" % count, what, False
    with open(os.path.join(directory, H), "w") as handle:
        handle.write(text.replace(old, new, 1))
    binary = os.path.join(directory, "test")
    build = subprocess.run(
        ["cc"] + mode_flags + CFLAGS + [os.path.join(directory, TEST), "-o", binary],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if build.returncode != 0:
        return ident, "DID NOT BUILD", what + "\n" + build.stdout[:400], False
    try:
        run = subprocess.run([binary], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return ident, "KILLED (timeout)", what, True
    if run.returncode == 0:
        return ident, "SURVIVED", what, False
    fails = sum(1 for line in run.stdout.splitlines() if line.startswith("FAIL busy"))
    return ident, "KILLED (%d combinations failed, exit %d)" % (fails, run.returncode), what, True


good = 0
bad = 0
with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
    jobs = [(m, mode, flags) for m in MUTATIONS for (mode, flags) in MODES]
    for job, (ident, state, what, ok) in zip(jobs, pool.map(run_one, jobs)):
        print("%s%s: %s -- %s" % (ident, job[1], state, what))
        if ok:
            good += 1
        else:
            bad += 1
print("%d mutations, %d killed, %d not killed" % (good + bad, good, bad))
sys.exit(1 if bad else 0)
PYEOF
