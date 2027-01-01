#!/bin/sh
# Mutation check of tests/loop-detach-host-test.c.
#
#   sh tests/loop-detach-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/block/loop.c; the test
# must FAIL for it (the copy is passed to the test script as LOOP).
# Prints `Dn: KILLED` or `Dn: SURVIVED` and exits 1 if any mutation survived,
# did not build or did not apply exactly once.  Nothing is removed: without a
# WORKDIR a new directory is made under build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/loop-detach-mut.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
SOURCE = "src/kern/block/loop.c"
TEST = "tests/loop-detach-host-test.sh"

# (id, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("D1", "\tif (loop == NULL || !loop->attached)\n",
     "\tif (loop == NULL || !loop->attached || loop->detaching)\n",
     "a disk that is being detached refuses its own buffers"),
    ("D2", "\t\terror = disk_sync_device(disk);\n",
     "\t\terror = bio_flush_device(disk);\n",
     "the file is flushed and the buffers are not written"),
    ("D3", "\t\terror = disk_sync_device(disk);\n",
     "\t\terror = buf_sync(disk);\n",
     "the file is not flushed"),
    ("D4", "\t\terror = disk_sync_device(disk);\n",
     "\t\terror = disk_sync_device(disk);\n\t\terror = 0;\n",
     "a flush that failed is not told"),
    ("D5", "\tif (media == 0 && (loop->flags & LOOP_READ_WRITE) != 0) {\n",
     "\tif (media == 0 && loop->flags != 0) {\n",
     "the file of a read-only disk is flushed"),
    ("D6", "\tloop->detaching = false;\n",
     "",
     "a detach that failed cannot be tried again"),
    ("D7", "!loop->attached || loop->detaching ? ENXIO : 0;",
     "!loop->attached ? ENXIO : 0;",
     "a disk that is going can still be opened"),
    ("D8", "\tif (loop->detaching) {\n",
     "\tif (0) {\n",
     "a second detach starts while one is under way"),
    ("D9", "\tif (access_mode != O_RDONLY && access_mode != O_RDWR)\n",
     "\tif (0)\n",
     "a file that cannot be read is attached"),
    ("D10", "\tif (access_mode != O_RDONLY && access_mode != O_RDWR)\n",
     "\tif (access_mode == O_WRONLY)\n",
     "a file opened only to be run is attached"),
    ("D11", "\tif (flags == LOOP_READ_WRITE && access_mode != O_RDWR)\n",
     "\tif (0)\n",
     "a file that cannot be written serves a writable disk"),
    ("D12", "\terror = disk_gone_if_idle(disk);\n",
     "\tdisk_gone(disk);\n\terror = 0;\n",
     "a disk in use is taken away"),
    ("D13", "\t\terror = disk_sync_device(disk);\n",
     "\t\terror = buf_sync(disk);\n\t\tif (error == 0)\n\t\t\terror = file_fsync_backend(loop->backing);\n",
     "a flush of the file that failed is not counted on the disk"),
    ("D14", "\t\terror = disk_sync_device(disk);\n",
     "\t\terror = disk_sync(disk);\n",
     "a disk that lost writes can never be detached"),
    ("D15", "\tmedia = disk_media_status(disk);\n",
     "\tmedia = 0;\n",
     "a disk whose file is on a medium that is gone stays for ever"),
]

bad = 0
for ident, old, new, what in MUTATIONS:
    place = os.path.join(work, ident)
    os.makedirs(place, exist_ok=True)
    with open(os.path.join(root, SOURCE)) as stream:
        text = stream.read()
    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    copy = os.path.join(place, "loop.c")
    with open(copy, "w") as stream:
        stream.write(text.replace(old, new, 1))
    run = subprocess.run(
        ["sh", os.path.join(root, TEST), os.path.join(place, "work")],
        env=dict(os.environ, LOOP=copy), stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, timeout=600)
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
