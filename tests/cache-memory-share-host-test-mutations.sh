#!/bin/sh
# Mutation check of tests/cache-memory-share-host-test.sh.
#
#   sh tests/cache-memory-share-host-test-mutations.sh [WORKDIR]
#
# Applies six targeted mutations to copies of src/kern/block/cache.c and
# src/kern/block/buf.c (drop the physical free-memory floor check, make the
# buffer share check always true, drop the third reserve_bytes() attempt,
# drop the third-try floor guard, force the third-try floor guard to zero,
# and try the third attempt as mandatory) and verifies
# tests/cache-memory-share-host-test.sh FAILS on each.
#
# Nothing is removed: without a WORKDIR a fresh directory is created under
# build/tmp each run and printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/cache-memory-share-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

exec /usr/bin/python3 -I - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]

CACHE_PATH = "src/kern/block/cache.c"
BUF_PATH = "src/kern/block/buf.c"

MUTATIONS = [
    (
        "M1-drop-floor",
        CACHE_PATH,
        "\t\t/* Preserves the physical free-memory floor even inside a class's share. */\n"
        "\t\tabove_floor = cache_above_floor(memory.physical_free, bytes);\n"
        "\t\tif (!above_floor)\n"
        "\t\t\trefused = 1;\n",
        "\t\t/* Mutated: physical free-memory floor check removed. */\n"
        "\t\tabove_floor = 1;\n"
        "\t\t(void)memory;\n"
        "\t\tif (!above_floor)\n"
        "\t\t\trefused = 1;\n",
        "physical free-memory floor check removed",
    ),
    (
        "M2-always-share",
        CACHE_PATH,
        "\t\tif (current > target || bytes > target - current) {\n"
        "\t\t\twithin_share = cache_within_share(kind, bytes, floor);\n"
        "\t\t\tif (!within_share)\n"
        "\t\t\t\trefused = 1;\n"
        "\t\t}\n",
        "\t\tif (current > target || bytes > target - current) {\n"
        "\t\t\twithin_share = 1;\n"
        "\t\t\t(void)cache_within_share(kind, bytes, floor);\n"
        "\t\t\tif (!within_share)\n"
        "\t\t\t\trefused = 1;\n"
        "\t\t}\n",
        "buffer minimum share check always true",
    ),
    (
        "M3-drop-third-try",
        BUF_PATH,
        "\t\tif (error != 0 && !needed && cache_memory_above_floor != NULL) {\n"
        "\t\t\tabove_floor = cache_memory_above_floor(size);\n"
        "\t\t\tif (above_floor) {\n"
        "\t\t\t\treclaimed = buf_reclaim(size, 0);\n"
        "\t\t\t\tif (reclaimed != 0)\n"
        "\t\t\t\t\terror = cache_memory_reserve(kind, size, 1);\n"
        "\t\t\t}\n"
        "\t\t}\n",
        "\t\t/* Mutated: third try after direct buf_reclaim removed. */\n"
        "\t\t(void)above_floor;\n",
        "third try in buf.c reserve_bytes() removed",
    ),
    (
        "M4-drop-floor-guard",
        BUF_PATH,
        "\t\tif (error != 0 && !needed && cache_memory_above_floor != NULL) {\n"
        "\t\t\tabove_floor = cache_memory_above_floor(size);\n",
        "\t\tif (error != 0 && !needed) {\n"
        "\t\t\tabove_floor = 1;\n",
        "third-try floor guard removed in buf.c",
    ),
    (
        "M5-floor-guard-zero",
        BUF_PATH,
        "\t\t\tabove_floor = cache_memory_above_floor(size);\n",
        "\t\t\tabove_floor = 0;\n",
        "third-try floor guard forced to zero in buf.c",
    ),
    (
        "M6-third-try-mandatory",
        BUF_PATH,
        "\t\t\t\tif (reclaimed != 0)\n"
        "\t\t\t\t\terror = cache_memory_reserve(kind, size, 1);\n",
        "\t\t\t\tif (reclaimed != 0)\n"
        "\t\t\t\t\terror = cache_memory_reserve(kind, size, 0);\n",
        "third try in buf.c reserve_bytes() made mandatory",
    ),
]

bad = 0
for ident, relpath, old, new, what in MUTATIONS:
    mdir = os.path.join(work, ident)
    os.makedirs(mdir, exist_ok=True)
    cache_copy = os.path.join(mdir, "cache.c")
    buf_copy = os.path.join(mdir, "buf.c")
    shutil.copyfile(os.path.join(root, CACHE_PATH), cache_copy)
    shutil.copyfile(os.path.join(root, BUF_PATH), buf_copy)

    target_copy = cache_copy if relpath == CACHE_PATH else buf_copy
    with open(target_copy, "r", encoding="utf-8") as fp:
        text = fp.read()

    count = text.count(old)
    if count != 1:
        print("%s: NOT APPLIED (found %d times) -- %s" % (ident, count, what))
        bad += 1
        continue

    with open(target_copy, "w", encoding="utf-8") as fp:
        fp.write(text.replace(old, new, 1))

    run_dir = os.path.join(mdir, "run")
    os.makedirs(run_dir, exist_ok=True)
    env = dict(os.environ)
    env["CACHE_C"] = cache_copy
    env["BUF_C"] = buf_copy
    env["TMPDIR"] = os.path.join(root, "build", "tmp")

    proc = subprocess.run(
        ["sh", os.path.join(root, "tests/cache-memory-share-host-test.sh"), run_dir],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        timeout=300,
    )
    log_path = os.path.join(mdir, "mutation.log")
    with open(log_path, "w", encoding="utf-8") as fp:
        fp.write(proc.stdout)

    if proc.returncode == 0:
        print("%s: SURVIVED -- %s (see %s)" % (ident, what, log_path))
        bad += 1
    elif "BUILD FAILED" in proc.stdout:
        print("%s: DID NOT BUILD -- %s (see %s)" % (ident, what, log_path))
        bad += 1
    else:
        print("%s: KILLED -- %s" % (ident, what))

print("%d mutations, %d bad" % (len(MUTATIONS), bad))
sys.exit(1 if bad else 0)
PYEOF
