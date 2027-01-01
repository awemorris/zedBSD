#!/bin/sh
# Host test of what the editing characters leave on the screen of a terminal.
#
#   sh tests/tty-edit-host-test.sh [ROOT]
#
# tty.c cannot be built on the host, so this cuts out of it the functions that
# edit a canonical line (tty_canonical_byte_locked and what it calls), and
# builds tests/tty-edit-host-test.c over them and the output processing of
# src/kern/tty.  The test types keys, sends the echo to a small terminal of its
# own, and compares the row that terminal shows.
#
# Environment: TTY_C names a copy of src/kern/tty/tty.c to test, TESTS the
# directory of tty-edit-host-test.c, and WORK a directory for the build.  The
# last line is `tty-edit-host-test: ok` or a failure line; the status is 0 when
# it passed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
TTY_C=${TTY_C:-$ROOT/src/kern/tty/tty.c}
TESTS=${TESTS:-$ROOT/tests}
WORK=${WORK:-$ROOT/build/tmp/tty-edit-host}
mkdir -p "$WORK"
export TTY_C WORK
/usr/bin/python3 -I - <<'PY' || { echo "tty-edit-host-test: FAIL (cannot cut the functions out of tty.c)"; exit 1; }
import os
import re
import sys

text = open(os.environ["TTY_C"]).read()
out = []

# The bounds of the queue, the line and the echo.
for name in ("TTY_VDISABLE", "TTY_CANON_MAX", "TTY_ECHO_[A-Z_]*"):
    for match in re.finditer(r"^#define " + name + r" .*$", text, re.M):
        out.append(match.group(0))

out.append(text[text.index("enum tty_edit_action {"):text.index("};", text.index("enum tty_edit_action {")) + 3])

# Every function whose name begins as the editing ones do, declared first and then defined.
bodies = []
for match in re.finditer(r"^(tty_(?:input_index|input_set_mark|input_append_locked|edit_[a-z_]*|end_line_locked|cc_matches|"
                         r"echo_[a-z_]*|canonical_action|erase_word_locked|kill_line_locked|canonical_byte_locked))\($", text, re.M):
    begin = text.rfind("\n", 0, match.start() - 1) + 1
    end = text.index("\n}\n", begin) + 3
    body = text[begin:end]
    out.append(" ".join(body[:body.index("{")].split()) + ";")
    bodies.append(body)
if len(bodies) < 12:
    print("only %d functions" % len(bodies))
    sys.exit(1)

open(os.path.join(os.environ["WORK"], "extracted.h"), "w").write("\n".join(out + bodies) + "\n")
PY
SOURCES="$ROOT/src/kern/tty/tty-output.c $ROOT/src/kern/tty/tty-input.c"
[ -f "$ROOT/src/kern/tty/tty-column.c" ] && SOURCES="$SOURCES $ROOT/src/kern/tty/tty-column.c"
# The kernel's copy of the width tables holds the ranges of the C library's.
libc_ranges=$(grep '^	{ 0x' "$ROOT/src/libc/columns.h")
kernel_ranges=$(grep '^	{ 0x' "$ROOT/src/kern/tty/tty-columns.h")
if [ -z "$libc_ranges" ] || [ "$libc_ranges" != "$kernel_ranges" ]; then
	echo "tty-edit-host-test: FAIL (src/kern/tty/tty-columns.h differs from src/libc/columns.h)"
	exit 1
fi
# shellcheck disable=SC2086
cc -std=c99 -O1 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -DEXTRACTED="\"$WORK/extracted.h\"" -I"$ROOT/src" -I"$ROOT/include" \
    "$TESTS/tty-edit-host-test.c" $SOURCES -o "$WORK/test" >"$WORK/build.log" 2>&1 ||
	{ cat "$WORK/build.log"; echo "tty-edit-host-test: FAIL (does not build)"; exit 1; }
timeout 60 "$WORK/test"
