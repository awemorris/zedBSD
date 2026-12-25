#!/bin/sh
# Mutation check of tests/backing-claim-host-test.c.
#
#   sh tests/backing-claim-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/block/backing-claim.c;
# the test must FAIL for it (the copy is passed to the test script as SRC).
# A list broken into a loop hangs a scenario, so each has a short limit.
# The mutations of the locking run under ThreadSanitizer.  Prints `Mn: KILLED`
# or `Mn: SURVIVED` and exits 1 if any mutation survived, did not build or did
# not apply exactly once.  Nothing is removed: without a WORKDIR a new
# directory is made under build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/backing-claim-mut.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
SOURCE = "src/kern/block/backing-claim.c"
TEST = "tests/backing-claim-host-test.sh"

WALK = "for (mutation = mutation_list; mutation != NULL; mutation = mutation->next) {\n"
NO_WALK = "for (mutation = NULL; mutation != NULL; mutation = mutation->next) {\n"

# (id, edits, sanitizers or None, what the mistake is); an edit is
# (text to find, replacement, which occurrence or None for the only one).
MUTATIONS = [
    ("M1", [("\tif (atomic_raw_load_acquire(&guard->active) != 0U) {\n", "\tif (1) {\n", None)],
     None, "whether a record is active is not judged again under the lock"),
    ("M2", [("\t\t\tguard->previous->next = guard->next;\n", "\t\t\t(void)0;\n", None)],
     None, "the record before keeps the one that left"),
    ("M3", [("\t\t\tguard->next->previous = guard->previous;\n", "\t\t\t(void)0;\n", None)],
     None, "the record after keeps the one that left"),
    ("M4", [("\t\t\tmutation_list = guard->next;\n", "\t\t\t(void)0;\n", None)],
     None, "the head stays on the record that left"),
    ("M5", [("\t\tmutation_clear(guard);\n\t}\n", "\t}\n", None)],
     None, "an ended record stays active"),
    ("M6", [(WALK, NO_WALK, 1)], None, "a file claim passes over the reservations"),
    ("M7", [(WALK, NO_WALK, 2)], None, "a claim's extents pass over the reservations"),
    ("M8", [(WALK, NO_WALK, 3)], None, "a raw claim passes over the reservations"),
    ("M9", [(WALK, NO_WALK, 4)], None, "a nested raw write inherits nothing"),
    ("M10", [(WALK, NO_WALK, 5)], None, "a filesystem write takes no owner"),
    ("M11", [("\t\t\tif (inherited != NULL &&\n\t\t\t    mutation->generation <= inherited->generation)\n\t\t\t\tcontinue;\n",
              "", None)], None, "the oldest filesystem write is inherited"),
    ("M12", [("\t\t\tif (mutation->generation <= selected_generation)\n",
              "\t\t\tif (selected_generation != 0 && mutation->generation >= selected_generation)\n", None)],
     None, "the oldest owned file write is taken"),
    ("M13", [("\t\t\t    mutation->execution != execution)\n\t\t\t\tcontinue;\n\t\t\tif (!range_overlap",
              "\t\t\t    0)\n\t\t\t\tcontinue;\n\t\t\tif (!range_overlap", None)],
     None, "another thread's filesystem write is inherited"),
    ("M14", [("\t\t\t    mutation->execution != execution ||\n\t\t\t    mutation->owner == NULL)\n",
              "\t\t\t    mutation->owner == NULL)\n", None)],
     None, "another thread's owner is taken"),
    ("M15", [("\tatomic_raw_store_release(&guard->active, 0U);\n\n\t/* Canonicalizes the range. */\n\terror = canonical_range(disk, block, count, &range);\n\tif (error != 0)\n\t\treturn error;\n\n\t/* Reserves the raw mutation. */\n",
              "\n\t/* Canonicalizes the range. */\n\terror = canonical_range(disk, block, count, &range);\n\tif (error != 0)\n\t\treturn error;\n\n\t/* Reserves the raw mutation. */\n", None)],
     None, "a refused raw begin leaves the record as it was"),
    ("M16", [("\tmutation_list = guard;\n\tatomic_raw_store_release(&guard->active, 1U);\n",
              "\tatomic_raw_store_release(&guard->active, 1U);\n", None)],
     None, "a record is never put in the list"),
    ("M17", [("\tirq = spin_lock_irqsave(&claim_lock);\n\n\t/* Looks again,",
              "\tirq = 0;\n\n\t/* Looks again,", None),
             ("\t\tmutation_clear(guard);\n\t}\n\n\tspin_unlock_irqrestore(&claim_lock, irq);\n",
              "\t\tmutation_clear(guard);\n\t}\n\n\t(void)irq;\n", None)],
     "thread", "a record is taken out without the lock"),
    ("M18", [("\tmutation_clear(guard);\n\n\tirq = spin_lock_irqsave(&claim_lock);\n",
              "\tmutation_clear(guard);\n\n\tirq = 0;\n", None),
             ("\tatomic_raw_store_release(&guard->active, 1U);\n\nout:\n\n\tspin_unlock_irqrestore(&claim_lock, irq);\n",
              "\tatomic_raw_store_release(&guard->active, 1U);\n\nout:\n\n\t(void)irq;\n", None)],
     "thread", "a record is put in without the lock"),
    ("M19", [("\tif (atomic_raw_load_acquire(&guard->active) == 0U)\n\t\treturn;\n", "", None)],
     None, "a record that holds nothing takes the lock"),
    ("M20", [("\tatomic_raw_store_release(&guard->active, 0U);\n}\n", "\tguard->active = 0U;\n}\n", None)],
     "thread", "active is cleared without the atomic store"),
    ("M21", [("\t\tmutation_clear(guard);\n\t}\n",
              "\t\tmutation_clear(guard);\n\t\tguard->next = NULL;\n\t\tguard->previous = NULL;\n\t\tguard->generation = 0;\n\t}\n", None)],
     "thread", "the record is written after it is made inactive"),
    ("M22", [("\t\tif (mutation->key_valid || !mutation->range_valid)\n", "\t\tif (!mutation->range_valid)\n", None)],
     None, "finalization takes a file's reservation for a raw one"),
    ("M23", [("\tmutation_clear(guard);\n\n\tirq = spin_lock_irqsave(&claim_lock);\n",
              "\tirq = spin_lock_irqsave(&claim_lock);\n", None)],
     None, "a new reservation keeps what its record held before"),
    ("M24", [("\t\tif (guard->previous == NULL && mutation_list != guard)\n", "\t\tif (0)\n", None)],
     None, "the head is not checked before a record is taken out"),
    ("M25", [("\t\tif (guard->next != NULL && guard->next->previous != guard)\n", "\t\tif (0)\n", None)],
     None, "the follower is not checked before a record is taken out"),
    ("M26", [("\t\tif (guard->previous != NULL && guard->previous->next != guard)\n", "\t\tif (0)\n", None)],
     None, "the neighbor before is not checked before a record is taken out"),
]

with open(os.path.join(root, SOURCE)) as handle:
    original = handle.read()

failed = False
for identifier, edits, sanitizers, mistake in MUTATIONS:
    text = original
    applied = True
    for find, replace, occurrence in edits:
        count = text.count(find)
        if occurrence is None:
            if count != 1:
                applied = False
                break
            text = text.replace(find, replace)
        else:
            if count < occurrence:
                applied = False
                break
            position = -1
            for _ in range(occurrence):
                position = text.index(find, position + 1)
            text = text[:position] + replace + text[position + len(find):]
    if not applied:
        print("%s: DID NOT APPLY (%s)" % (identifier, mistake))
        failed = True
        continue
    directory = os.path.join(work, identifier)
    os.makedirs(directory, exist_ok=True)
    copy = os.path.join(directory, "backing-claim.c")
    with open(copy, "w") as handle:
        handle.write(text)
    environment = dict(os.environ)
    environment["SRC"] = copy
    environment["LIMIT"] = "30"
    if sanitizers is not None:
        environment["SAN"] = sanitizers
    result = subprocess.run(["sh", os.path.join(root, TEST), os.path.join(directory, "run")],
                            env=environment, capture_output=True, text=True, timeout=600)
    if "BUILD FAILED" in result.stdout:
        print("%s: DID NOT BUILD (%s)" % (identifier, mistake))
        failed = True
    elif result.returncode == 0:
        print("%s: SURVIVED (%s)" % (identifier, mistake))
        failed = True
    else:
        lines = [line for line in result.stdout.splitlines() if ": FAIL (" in line]
        print("%s: KILLED (%s) by %s" % (identifier, mistake, lines[0] if lines else "?"))
    sys.stdout.flush()

sys.exit(1 if failed else 0)
PYEOF
