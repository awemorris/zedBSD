#!/bin/sh
# Mutation check of tests/io-error-host-test.c.
#
#   sh tests/io-error-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/block/io.c or
# src/kern/vfs/file.c; the scenarios named for it must FAIL.  Prints
# `ID: KILLED` or `ID: SURVIVED` and exits 1 if any mutation survived, did
# not build, or did not apply once.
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
	WORK=$(mktemp -d "$ROOT/build/tmp/io-error-mut.XXXXXX") || exit 1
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

MUTATIONS = [
    ("E1", FILE_C,
     "\t\t\tif (observed != 0 && io_error_told != NULL)\n\t\t\t\tio_error_told(&inode->i_write_error, snapshot.sequence);\n",
     "",
     "file_fsync does not call io_error_told for file write errors",
     ["told-hides-from-later-open", "direct-fsync-failure-marks-told"]),
    ("E2", FILE_C,
     "\t\t\tif (observed != 0 && io_error_told != NULL)\n\t\t\t\tio_error_told(&inode->i_mount->m_metadata_error, snapshot.sequence);\n",
     "",
     "file_fsync does not call io_error_told for mount metadata errors",
     ["told-hides-from-later-open"]),
    ("E3", IO,
     "\tseen = state->seen;\n",
     "\tseen = state->sequence;\n",
     "io_error_open returns recorded sequence instead of seen",
     ["io-error-ledger", "untold-shown-to-later-open", "new-failure-after-told-shown", "sync-does-not-mark-told"]),
    ("E4", IO,
     "\tif (sequence > state->seen)\n\t\tstate->seen = sequence;\n",
     "\tstate->seen = sequence;\n",
     "io_error_told rewinds seen on an older sequence",
     ["io-error-ledger"]),
    ("E5", IO,
     "\tif (state->sequence != UINT64_MAX)\n\t\tstate->sequence++;\n\tstate->error = error;\n",
     "\tif (state->sequence != UINT64_MAX)\n\t\tstate->sequence++;\n\tstate->seen = state->sequence;\n\tstate->error = error;\n",
     "io_error_record advances seen",
     ["io-error-ledger", "untold-shown-to-later-open"]),
    ("E6", FILE_C,
     "\t/* Starts error cursors past failures already reported to another opener. */\n\tfile_init_error_cursors(file);\n\n\t*file_owned = 0;\n\t*result = file;\n\treturn 0;\n\nfail_file:",
     "\t*file_owned = 0;\n\t*result = file;\n\treturn 0;\n\nfail_file:",
     "file_openat_once does not initialize error cursors",
     ["told-hides-from-later-open", "overlay-open-redirect-and-pseudo"]),
    ("E7", FILE_C,
     "\t/* Starts error cursors past failures already reported to another opener. */\n\tfile_init_error_cursors(file);\n\n\t*result = file;\n\treturn 0;\n}\n\n/*\n * Opens an already resolved path for the kernel itself",
     "\t*result = file;\n\treturn 0;\n}\n\n/*\n * Opens an already resolved path for the kernel itself",
     "file_open_resolved_class does not initialize error cursors",
     ["told-hides-from-later-open", "overlay-open-redirect-and-pseudo"]),
    ("E8", FILE_C,
     "\tfile->f_offset = 0;\n\tif (file->f_ops != NULL && file->f_ops->open != NULL) {\n\t\terror = file->f_ops->open(file);\n\t\tif (error != 0) {\n\t\t\tif (file->f_write_access != NULL)\n\t\t\t\tinode_write_access_end(file->f_write_access);\n\t\t\tfile->f_write_access = NULL;\n\t\t\tpath_release(&file->f_path);\n\t\t\tfile->f_inode = NULL;\n\t\t\tfile->f_vm_inode = NULL;\n\t\t\tfile->f_ops = NULL;\n\t\t\tfile->f_data = NULL;\n\t\t\tfile->f_inner = NULL;\n\t\t\tfile->f_keeper = NULL;\n\t\t\tfile->f_offset = 0;\n\t\t\tatomic_store_release(&file->f_flags, 0U);\n\t\t\tif (error == ESTALE && external_mount != 0)\n\t\t\t\t*external_stale_out = 1;\n\t\t\tgoto fail_file;\n\t\t}\n\t}\n\n\t/* A node that stands for a descriptor gives back that descriptor. */\n\tif (file->f_inode != NULL && file->f_inode->i_descriptor_alias != 0U) {\n\t\terror = file_substitute_descriptor(file->f_inode, flags,\n\t\t    &substitute);\n\t\tpath_release(&file->f_path);\n\t\tfile_free(file);\n\t\t*file_owned = 0;\n\t\tif (error != 0)\n\t\t\treturn error;\n\t\t*result = substitute;\n\t\treturn 0;\n\t}\n\n\t/* Starts error cursors past failures already reported to another opener. */\n\tfile_init_error_cursors(file);\n\n",
     "\tfile->f_offset = 0;\n\t/* Starts error cursors past failures already reported to another opener. */\n\tfile_init_error_cursors(file);\n\n\tif (file->f_ops != NULL && file->f_ops->open != NULL) {\n\t\terror = file->f_ops->open(file);\n\t\tif (error != 0) {\n\t\t\tif (file->f_write_access != NULL)\n\t\t\t\tinode_write_access_end(file->f_write_access);\n\t\t\tfile->f_write_access = NULL;\n\t\t\tpath_release(&file->f_path);\n\t\t\tfile->f_inode = NULL;\n\t\t\tfile->f_vm_inode = NULL;\n\t\t\tfile->f_ops = NULL;\n\t\t\tfile->f_data = NULL;\n\t\t\tfile->f_inner = NULL;\n\t\t\tfile->f_keeper = NULL;\n\t\t\tfile->f_offset = 0;\n\t\t\tatomic_store_release(&file->f_flags, 0U);\n\t\t\tif (error == ESTALE && external_mount != 0)\n\t\t\t\t*external_stale_out = 1;\n\t\t\tgoto fail_file;\n\t\t}\n\t}\n\n\t/* A node that stands for a descriptor gives back that descriptor. */\n\tif (file->f_inode != NULL && file->f_inode->i_descriptor_alias != 0U) {\n\t\terror = file_substitute_descriptor(file->f_inode, flags,\n\t\t    &substitute);\n\t\tpath_release(&file->f_path);\n\t\tfile_free(file);\n\t\t*file_owned = 0;\n\t\tif (error != 0)\n\t\t\treturn error;\n\t\t*result = substitute;\n\t\treturn 0;\n\t}\n\n",
     "file_openat_once initializes error cursors before f_ops->open",
     ["overlay-open-redirect-and-pseudo"]),
]

tree = os.path.join(work, "tree")
os.makedirs(os.path.join(tree, "src/kern/block"), exist_ok=True)
os.makedirs(os.path.join(tree, "src/kern/vfs"), exist_ok=True)
shutil.copytree(os.path.join(root, "include"), os.path.join(tree, "include"))
for subdir in ("src/kern/block", "src/kern/vfs"):
    for name in os.listdir(os.path.join(root, subdir)):
        if name.endswith(".h"):
            shutil.copy(os.path.join(root, subdir, name),
                        os.path.join(tree, subdir, name))
for rel in (IO, FILE_C, MOUNT):
    shutil.copy(os.path.join(root, rel), os.path.join(tree, rel))

base = subprocess.run(
    ["sh", os.path.join(root, "tests/io-error-host-test.sh"),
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
        ["sh", os.path.join(root, "tests/io-error-host-test.sh"),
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
