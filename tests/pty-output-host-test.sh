#!/bin/sh
# Host test of how a pseudo terminal's output reaches its master, run on the
# functions of src/kern/tty/tty.c themselves.
#
#   sh tests/pty-output-host-test.sh [ROOT]
#
# tty.c cannot be built on the host, so this cuts out of it the pseudo
# terminal's output path and the echo of an erased character and of a killed
# line, and builds tests/pty-output-host-test.c over them with the output
# processing (src/kern/tty/tty-output.c and tty-column.c).
#
# Environment: TTY_C names a copy of src/kern/tty/tty.c to test and WORK a
# directory for the build.  The last line is `pty-output-host-test: ok` or a
# failure line; the status is 0 when it passed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
TTY_C=${TTY_C:-$ROOT/src/kern/tty/tty.c}
WORK=${WORK:-$ROOT/build/tmp/pty-output-host}
mkdir -p "$WORK"
export TTY_C WORK
/usr/bin/python3 -I - <<'PY' || { echo "pty-output-host-test: FAIL (cannot cut the functions out of tty.c)"; exit 1; }
import os
import re
import sys

text = open(os.environ["TTY_C"]).read()
out = []

# The macros that size the ring, the echo and the gathered run.
for name in ("PTY_OUTPUT_MAX", "TTY_ECHO_MAX", "TTY_ECHO_RUBOUT_MAX", "TTY_PTY_RUN_MAX"):
    match = re.search(r"^#define " + name + r" .*$", text, re.M)
    if match is not None:
        out.append(match.group(0))

# The functions: a definition starts at the type line before "name(" and ends
# at the first "}" in column 0.
for name in ("tty_input_index", "tty_edit_remove_last_locked", "tty_echo_append",
             "tty_echo_form", "tty_echo_character", "tty_echo_rub_out", "tty_edit_column",
             "tty_edit_remove_character_locked", "tty_edit_reprint_locked",
             "tty_edit_show_taken_back_locked", "tty_kill_line_locked", "tty_output_nonblocking",
             "tty_output_snapshot", "tty_output_set_column", "pty_output_bytes",
             "tty_output_pty"):
    begin = text.find("\n" + name + "(\n")
    if begin < 0:
        print("no function " + name)
        sys.exit(1)
    begin = text.rfind("\n", 0, begin) + 1
    end = text.index("\n}\n", begin) + 3
    out.append(text[begin:end])

open(os.path.join(os.environ["WORK"], "extracted.h"), "w").write("\n".join(out) + "\n")
PY
cc -std=gnu99 -O1 -g -Wall -Wextra -Werror -Wno-unused-function \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -DKERN_UAPI_NATIVE -I"$ROOT/src" -I"$ROOT/include" \
    -DPTY_EXTRACTED="\"$WORK/extracted.h\"" \
    "$ROOT/tests/pty-output-host-test.c" "$ROOT/src/kern/tty/tty-output.c" "$ROOT/src/kern/tty/tty-column.c" -o "$WORK/test" >"$WORK/build.log" 2>&1 ||
	{ cat "$WORK/build.log"; echo "pty-output-host-test: FAIL (does not build)"; exit 1; }
timeout 60 "$WORK/test"
