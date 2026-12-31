#!/bin/sh
# Mutation check of tests/io-error-passing-host-test.c.
#
#   sh tests/io-error-passing-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/block/io.c,
# src/kern/vfs/file.c, src/kern/vfs/mount.c, or src/kern/vm/object-sync.c;
# the scenarios named for it must FAIL.  Prints `ID: KILLED` or `ID: SURVIVED`
# and exits 1 if any mutation survived, did not build, or did not apply once.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK" || exit 1
else
	WORK=$(mktemp -d "$ROOT/build/tmp/io-error-passing-mut.XXXXXX") || exit 1
fi
echo "work directory: $WORK"

exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]

IO = "src/kern/block/io.c"
FILE_C = "src/kern/vfs/file.c"
MOUNT = "src/kern/vfs/mount.c"
SYNC = "src/kern/vm/object-sync.c"

MUTATIONS = [
    ("P1", IO, "if (error == ENOMEM)\n\t\treturn 1;",
     "if (error == ENOMEM)\n\t\treturn 0;",
     "ENOMEM is not treated as passing",
     ["io-error-passes-classify", "file-fsync-backend-passing", "mount-sync-passing"]),
    ("P2", IO, "if (error == EINTR)\n\t\treturn 1;",
     "if (error == EINTR)\n\t\treturn 0;",
     "EINTR is not treated as passing",
     ["io-error-passes-classify", "file-fsync-backend-passing", "mount-sync-passing"]),
    ("P3", IO, "if (error == EBUSY)\n\t\treturn 1;",
     "if (error == EBUSY)\n\t\treturn 0;",
     "EBUSY is not treated as passing",
     ["io-error-passes-classify", "file-fsync-backend-passing", "mount-sync-passing"]),
    ("P4", IO, "if (error == EAGAIN)\n\t\treturn 1;",
     "if (error == EAGAIN)\n\t\treturn 0;",
     "EAGAIN is not treated as passing",
     ["io-error-passes-classify", "file-fsync-backend-passing", "mount-sync-passing"]),
    ("P5", IO, "\t/* Any other error stays. */\n\treturn 0;",
     "\t/* Any other error stays. */\n\treturn 1;",
     "every error is treated as passing",
     ["io-error-passes-classify", "file-fsync-vm-passing"]),
    ("P6", FILE_C, "error != EOPNOTSUPP && !passes && io_error_record != NULL",
     "error != EOPNOTSUPP && passes >= 0 && io_error_record != NULL",
     "file_fsync records passing errors",
     ["file-fsync-backend-passing", "file-fsync-passing-only"]),
    ("P7", MOUNT, "\t\tpasses = 0;\n\t\tif (io_error_passes != NULL)\n\t\t\tpasses = io_error_passes(error);\n\t\tif (error != EINVAL && error != EBADF && error != EOPNOTSUPP &&\n\t\t    !passes && io_error_record != NULL)\n\t\t\tio_error_record(&mountp->m_write_error, error);\n\t}\n\n\t/* Reports the failure. */",
     "\t\tpasses = 0;\n\t\tif (io_error_passes != NULL)\n\t\t\tpasses = io_error_passes(error);\n\t\tif (error != EINVAL && error != EBADF && error != EOPNOTSUPP &&\n\t\t    passes >= 0 && io_error_record != NULL)\n\t\t\tio_error_record(&mountp->m_write_error, error);\n\t}\n\n\t/* Reports the failure. */",
     "mount_sync_backend records passing errors",
     ["mount-sync-passing"]),
    ("P8", MOUNT, "\t\tpasses = 0;\n\t\tif (io_error_passes != NULL)\n\t\t\tpasses = io_error_passes(error);\n\t\tif (error != EINVAL && error != EBADF && error != EOPNOTSUPP &&\n\t\t    !passes && io_error_record != NULL)\n\t\t\tio_error_record(&mountp->m_write_error, error);\n\t}\n\n\t/* Mount sync observes",
     "\t\tpasses = 0;\n\t\tif (io_error_passes != NULL)\n\t\t\tpasses = io_error_passes(error);\n\t\tif (error != EINVAL && error != EBADF && error != EOPNOTSUPP &&\n\t\t    passes >= 0 && io_error_record != NULL)\n\t\t\tio_error_record(&mountp->m_write_error, error);\n\t}\n\n\t/* Mount sync observes",
     "mount_sync_buffer records passing errors",
     ["mount-sync-passing"]),
    ("P9", SYNC, "\tif (passes)\n\t\treturn;\n\n\t/* A kernel without the records",
     "\tif (passes && 0)\n\t\treturn;\n\n\t/* A kernel without the records",
     "record_failure records passing errors",
     ["file-fsync-vm-passing", "mount-sync-passing", "object-sync-passing-dirty"]),
    ("P10", SYNC, "\t\tif (first_error == 0 || passes || unrecorded) {\n\t\t\trecorded_error = EIO;\n\t\t\tunrecorded = 0;\n\t\t}",
     "\t\tif (0 && (first_error == 0 || passes || unrecorded)) {\n\t\t\trecorded_error = EIO;\n\t\t\tunrecorded = 0;\n\t\t}",
     "dropped dirty pages under a passing error fail to record EIO",
     ["object-sync-dropped-under-passing"]),
]

tree = os.path.join(work, "tree")
os.makedirs(os.path.join(tree, "src/kern/block"), exist_ok=True)
os.makedirs(os.path.join(tree, "src/kern/vfs"), exist_ok=True)
os.makedirs(os.path.join(tree, "src/kern/vm"), exist_ok=True)
shutil.copytree(os.path.join(root, "include"), os.path.join(tree, "include"))
for subdir in ("src/kern/block", "src/kern/vfs", "src/kern/vm"):
    for name in os.listdir(os.path.join(root, subdir)):
        if name.endswith(".h"):
            shutil.copy(os.path.join(root, subdir, name),
                        os.path.join(tree, subdir, name))
for rel in (IO, FILE_C, MOUNT, SYNC):
    shutil.copy(os.path.join(root, rel), os.path.join(tree, rel))

base = subprocess.run(
    ["sh", os.path.join(root, "tests/io-error-passing-host-test.sh"),
     os.path.join(work, "unmutated")],
    env=dict(os.environ, TREE=tree), stdout=subprocess.PIPE,
    stderr=subprocess.STDOUT, text=True, timeout=180)
if base.returncode != 0:
    print("UNMUTATED FAILED:\n" + base.stdout)
    sys.exit(1)
print("unmutated: PASS")

bad = 0
for ident, rel, old, new, what, expected in MUTATIONS:
    src_path = os.path.join(root, rel)
    dst_path = os.path.join(tree, rel)
    with open(src_path) as stream:
        text = stream.read()
    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue
    with open(dst_path, "w") as stream:
        stream.write(text.replace(old, new, 1))
    run = subprocess.run(
        ["sh", os.path.join(root, "tests/io-error-passing-host-test.sh"),
         os.path.join(work, ident)],
        env=dict(os.environ, TREE=tree, ONLY=" ".join(expected)),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=180)
    shutil.copy(src_path, dst_path)
    if "BUILD FAILED" in run.stdout:
        print("%s: DID NOT BUILD -- %s" % (ident, what))
        bad += 1
        continue
    missed = [s for s in expected if (s + ": FAIL") not in run.stdout]
    if missed:
        print("%s: SURVIVED (missed: %s) -- %s" % (ident, ", ".join(missed), what))
        bad += 1
    else:
        print("%s: KILLED (%s) -- %s" % (ident, ", ".join(expected), what))

print("%d of %d mutations killed" % (len(MUTATIONS) - bad, len(MUTATIONS)))
sys.exit(1 if bad else 0)
PYEOF
