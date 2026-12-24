#!/bin/sh
# Mutation check of tests/loop-short-write-host-test.c.
#
#   sh tests/loop-short-write-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/block/loop.c; the test
# must FAIL for it (the copy is passed to the test script as TREE).
# Prints `Ln: KILLED` or `Ln: SURVIVED` and exits 1 if any mutation survived,
# did not build or did not apply exactly once.  Nothing is removed: without a
# WORKDIR a new directory is made under build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/loop-short-write-mut.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
SOURCE = "src/kern/block/loop.c"
TEST = "tests/loop-short-write-host-test"

# (id, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("L1", "if (bio->b_op == BIO_WRITE &&\n",
     "if (0 &&\n",
     "a short write is not made again"),
    ("L2", "\t\t\tdone += rest;\n",
     "\t\t\t(void)rest;\n",
     "the bio does not get the bytes of the second write"),
    ("L3", "(const char *)bio->b_data + done,",
     "(const char *)bio->b_data,",
     "the rest is taken from the start of the bytes"),
    ("L4", "(off_t)offset64 + (off_t)done,",
     "(off_t)offset64,",
     "the rest is written where the first bytes went"),
    ("L5", "stayed short. */\n\t\terror = EIO;",
     "stayed short. */\n\t\terror = bio->b_op == BIO_WRITE ? ENOSPC : EIO;",
     "a write that stays short is called a full volume"),
    ("L6", "if (bio->b_op == BIO_WRITE &&\n",
     "if (bio->b_op != BIO_FLUSH &&\n",
     "a short read is made again as a write"),
    ("L7", "\t\t\terror = (int)-rest;\n",
     "\t\t\terror = EIO;\n",
     "the error of the second write is not told"),
]

bad = 0
for ident, old, new, what in MUTATIONS:
    tree = os.path.join(work, ident)
    os.makedirs(os.path.join(tree, "src/kern/block"), exist_ok=True)
    os.makedirs(os.path.join(tree, "tests"), exist_ok=True)
    shutil.copy(os.path.join(root, TEST + ".c"), os.path.join(tree, TEST + ".c"))
    with open(os.path.join(root, SOURCE)) as stream:
        text = stream.read()
    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    with open(os.path.join(tree, SOURCE), "w") as stream:
        stream.write(text.replace(old, new, 1))
    run = subprocess.run(
        ["sh", os.path.join(root, TEST + ".sh"), os.path.join(tree, "work")],
        env=dict(os.environ, TREE=tree), stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, timeout=300)
    if run.returncode == 0:
        print("%s: SURVIVED -- %s" % (ident, what))
        bad += 1
    elif "BUILD FAILED" in run.stdout:
        print("%s: DID NOT BUILD -- %s" % (ident, what))
        bad += 1
    else:
        print("%s: KILLED -- %s" % (ident, what))

print("%d of %d mutations killed" % (len(MUTATIONS) - bad, len(MUTATIONS)))
sys.exit(1 if bad else 0)
PYEOF
