#!/bin/sh
# Mutation check of tests/ar-archive-host-test.sh.
#
#   sh tests/ar-archive-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the ar, nm and strip sources;
# the test (run with TREE set to the copy) must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and exits 1 if any mutation survived or did
# not apply exactly once.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/ar-archive-mut}
mkdir -p "$WORK"
exec /usr/bin/python3 - "$ROOT" "$WORK" <<'PYEOF'
import os
import shutil
import subprocess
import sys

root = sys.argv[1]
work = sys.argv[2]
A = "userland/base/common/archive.c"
I = "userland/base/common/archive_index.c"
S = "userland/base/strip/main.c"
N = "userland/base/nm/main.c"
R = "userland/base/ar/main.c"
FILES = (A, I, S, N, R, "userland/base/common/archive.h",
         "userland/base/cc/lib/zc_args.c",
         "userland/base/cc/lib/zc_args.h",
         "userland/base/common/elf_symbols.c",
         "userland/base/common/elf_symbols.h",
         "userland/base/common/elf_strip.c",
         "userland/base/common/elf_strip.h",
         "userland/base/common/command.c",
         "userland/base/common/command.h")

# (id, file, text to find exactly once, replacement, what the mistake is)
MUTATIONS = [
    ("M1", A, "((size & 1) && write_all(fd, \"\\n\", 1))",
     "0",
     "the name table is not padded to an even size"),
    ("M2", I, "table_size += 60U + (table_size & 1U);",
     "table_size = 0;",
     "the index offsets do not count the name table"),
    ("M3", A, "\tif (!memcmp(field, \"/SYM64/\", 7))\n\t\treturn 1;",
     "\tif (field[0] == '/')\n\t\treturn 1;",
     "every name that starts with a slash is special"),
    ("M4", S, "different = strcmp(member->name, \"/SYM64\");",
     "different = 1;",
     "strip does not treat /SYM64 as an index"),
    ("M5", N, "member ? member : \"\", member ? \")\" : \"\",",
     "member ? member : \"\", \"\",",
     "the closing parenthesis of the member name is missing"),
    ("M6", R, "\"%b %e %H:%M %Y\"", "\"%Y\"",
     "ar -tv prints only the year"),
]

survived = 0
for ident, rel, find, replace, what in MUTATIONS:
    tree = os.path.join(work, ident)
    shutil.rmtree(tree, ignore_errors=True)
    for f in FILES:
        dst = os.path.join(tree, f)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy(os.path.join(root, f), dst)
    path = os.path.join(tree, rel)
    text = open(path).read()
    if text.count(find) != 1:
        print("%s: DID NOT APPLY (%s)" % (ident, what))
        survived = 1
        continue
    open(path, "w").write(text.replace(find, replace))
    env = dict(os.environ, TREE=tree)
    result = subprocess.run(
        ["sh", os.path.join(root, "tests/ar-archive-host-test.sh"),
         os.path.join(work, ident + "-run")],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if result.returncode != 0:
        print("%s: KILLED (%s)" % (ident, what))
    else:
        print("%s: SURVIVED (%s)" % (ident, what))
        survived = 1
sys.exit(survived)
PYEOF
