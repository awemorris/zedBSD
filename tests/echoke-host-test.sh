#!/bin/sh
# Host test of the ECHOKE kill of src/kern/tty/tty.c.
#
#   sh tests/echoke-host-test.sh [ROOT]
#
# tty.c cannot be built on the host, so this cuts out of it the functions that
# take the line back and echo the wiping (tty_kill_line_locked and what it
# calls) and the two macros that bound the echo, and builds
# tests/echoke-host-test.c over them and the output processing of
# src/kern/tty.
#
# Environment: TTY_C and TERMIOS_H name copies of src/kern/tty/tty.c and
# include/uapi/termios.h to test (the mutation check uses them) and WORK a
# directory for the build.  The last line is
# `echoke-host-test: ok` or a failure line; the status is 0 when it passed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
TTY_C=${TTY_C:-$ROOT/src/kern/tty/tty.c}
TERMIOS_H=${TERMIOS_H:-$ROOT/include/uapi/termios.h}
WORK=${WORK:-$ROOT/build/tmp/echoke-host}
mkdir -p "$WORK"
export TTY_C TERMIOS_H WORK
/usr/bin/python3 -I - <<'PY' || { echo "echoke-host-test: FAIL (cannot cut the functions out of tty.c)"; exit 1; }
import os
import re
import sys

text = open(os.environ["TTY_C"]).read()
termios = open(os.environ["TERMIOS_H"]).read()
out = []

# The values of the flags the kill looks at.
for name in ("ECHO", "ECHOE", "ECHOK", "ECHOCTL", "ECHOKE", "OPOST", "ONLCR"):
    match = re.search(r"^#define " + name + r"\s+.*$", termios, re.M)
    if match is None:
        print("no flag " + name)
        sys.exit(1)
    out.append(match.group(0))

# The macros that bound the echo.
for name in ("TTY_ECHO_MAX", "TTY_ECHO_RUBOUT_MAX"):
    match = re.search(r"^#define " + name + r" .*$", text, re.M)
    if match is None:
        print("no macro " + name)
        sys.exit(1)
    out.append(match.group(0))

# The functions: a definition starts at the type line before "name(" and ends at the first "}" in column 0.
for name in ("tty_input_index", "tty_echo_append",
             "tty_echo_form", "tty_echo_rub_out", "tty_edit_column", "tty_kill_line_locked"):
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
cc -std=c99 -O1 -Wall -Wextra -Werror -Wno-unused-function \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -DKERN_UAPI_NATIVE -I"$ROOT/src" -I"$ROOT/include" \
    -DECHOKE_EXTRACTED="\"$WORK/extracted.h\"" \
    "$ROOT/tests/echoke-host-test.c" "$ROOT/src/kern/tty/tty-output.c" "$ROOT/src/kern/tty/tty-column.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1 ||
	{ cat "$WORK/build.log"; echo "echoke-host-test: FAIL (does not build)"; exit 1; }
"$WORK/test"
