#!/bin/sh
# Host test of what the text console erases for a control sequence, in src/kern/tty/tty.c.
#
#   sh tests/tty-console-erase-host-test.sh [ROOT]
#
# tty.c cannot be built on the host, so this cuts out of it the functions that
# carry out a sequence, and builds tests/tty-console-erase-host-test.c
# over them and src/kern/tty/tty-csi.c.
#
# Environment: TTY_C names a copy of src/kern/tty/tty.c to test and WORK a
# directory for the build.  The last line is `tty-console-erase-host-test: ok`
# or a failure line; the status is 0 when it passed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
TTY_C=${TTY_C:-$ROOT/src/kern/tty/tty.c}
WORK=${WORK:-$ROOT/build/tmp/tty-console-erase-host}
mkdir -p "$WORK"
export TTY_C WORK
/usr/bin/python3 -I - <<'PY' || { echo "tty-console-erase-host-test: FAIL (cannot cut the functions out of tty.c)"; exit 1; }
import os
import sys

text = open(os.environ["TTY_C"]).read()
out = []

# A definition starts at the type line before "name(" and ends at the first "}" in column 0.
for name in ("tty_clear_span", "tty_console_csi"):
    marker = "\n" + name + "(\n"
    begin = text.find(marker)
    if begin < 0:
        print("no function " + name)
        sys.exit(1)
    begin = text.rfind("\n", 0, begin) + 1
    end = text.index("\n}\n", begin) + 3
    out.append(text[begin:end])

open(os.path.join(os.environ["WORK"], "extracted.h"), "w").write("\n".join(out) + "\n")
PY
cc -std=c99 -O1 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -DEXTRACTED="\"$WORK/extracted.h\"" -I"$ROOT/src" -I"$ROOT/include" \
    "$ROOT/tests/tty-console-erase-host-test.c" "$ROOT/src/kern/tty/tty-csi.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1 ||
	{ cat "$WORK/build.log"; echo "tty-console-erase-host-test: FAIL (does not build)"; exit 1; }
"$WORK/test"
