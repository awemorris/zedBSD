#!/bin/sh
# Static check of how the kill character is echoed under ECHOKE in
# src/kern/tty/tty.c, which has no host harness: the value of the flag, the
# bound on the line it wipes, and the shape of the decision (ECHOKE rubs the
# line out byte by byte, a line too long for the echo and a terminal without
# ECHOKE keep the ECHOK behaviour).
#
#   sh tests/echoke-static-test.sh [ROOT]
#
# Environment: TTY_C and TERMIOS_H name copies of src/kern/tty/tty.c and
# include/uapi/termios.h to check (the mutation check uses them).  A failed
# check prints a line starting with "FAIL:"; the last line is
# `echoke-static-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
TTY_C=${TTY_C:-$ROOT/src/kern/tty/tty.c}
TERMIOS_H=${TERMIOS_H:-$ROOT/include/uapi/termios.h}
export TTY_C TERMIOS_H
exec /usr/bin/python3 -I - <<'PY'
import os
import re
import sys

failed = 0


def check(ok, what):
    global failed
    if not ok:
        print("FAIL: " + what)
        failed = 1


def before(body, first, second):
    """True when both are in the body and the first comes before the second."""
    a = body.find(first)
    b = body.find(second)
    return 0 <= a < b


termios_h = open(os.environ["TERMIOS_H"]).read()
check(re.search(r"^#define ECHOKE\s+0x00000400U$", termios_h, re.M) is not None,
      "ECHOKE is 0x00000400U")
for name in ("ECHO", "ECHOE", "ECHOK", "ECHONL", "ICANON", "IEXTEN", "ISIG", "NOFLSH", "TOSTOP", "ECHOCTL"):
    match = re.search(r"^#define " + name + r"\s+0x([0-9A-Fa-f]+)U$", termios_h, re.M)
    check(match is not None and int(match.group(1), 16) != 0x400,
          "ECHOKE shares no value with " + name)

tty_c = open(os.environ["TTY_C"]).read()

# The bound: what the echo can hold, six characters for each byte rubbed out.
echo_max = re.search(r"^#define TTY_ECHO_MAX \((\d+)U \* (\d+)U \+ (\d+)U\)$", tty_c, re.M)
check(echo_max is not None, "TTY_ECHO_MAX has the expected form")
bound = re.search(r"^#define TTY_ECHO_KILL_RUBOUT_MAX \(\(TTY_ECHO_MAX - 4U\) / 6U\)$", tty_c, re.M)
check(bound is not None, "TTY_ECHO_KILL_RUBOUT_MAX is the echo's room less its reserve, over six")
if echo_max is not None:
    room = int(echo_max.group(1)) * int(echo_max.group(2)) + int(echo_max.group(3))
    check((room - 4) // 6 == 256, "the bound is 256 bytes")

begin = tty_c.index("\ntty_canonical_byte_locked(\n")
body = tty_c[begin:tty_c.index("\n}\n", begin)]
kill_case = body[body.index("case TTY_EDIT_KILL:"):]
kill_case = kill_case[:kill_case.index("case TTY_EDIT_WORD_ERASE:")]
check("tty_kill_line_locked(tty, result);" in kill_case,
      "the kill character takes the line back through tty_kill_line_locked")
begin = tty_c.index("\ntty_kill_line_locked(\n")
kill = tty_c[begin:tty_c.index("\n}\n", begin)]

check("(lflag & (ECHO | ECHOKE)) == (ECHO | ECHOKE)" in kill,
      "the kill rubs the line out only with ECHO and ECHOKE both set")
check("edit_length <= TTY_ECHO_KILL_RUBOUT_MAX" in kill,
      "the kill rubs the line out only when the echo has room for it")
check("while (tty->input_used != tty->line_used)" in kill and
      "erased = tty_edit_remove_last_locked(tty);" in kill and
      "tty_echo_erase(tty, result, erased);" in kill,
      "the kill takes the line back one byte at a time and echoes each rubout")
check(before(kill, "tty_echo_erase(tty, result, erased);", "tty->input_head = tty_input_index(tty, tty->line_used);"),
      "the rubout comes before the ECHOK behaviour, which stays for the other cases")
check(before(kill, "ECHOKE", "ECHOK) != 0"),
      "ECHOKE is decided before ECHOK")
check("if ((lflag & ECHOK) != 0)\n\t\ttty_echo_append(result, '\\n');" in kill,
      "ECHOK still ends the line with a new line when the rubout is not done")
check("tty->input_used = tty->line_used;" in kill,
      "the line is still taken back whole when the rubout is not done")

print("echoke-static-test: " + ("FAIL" if failed else "PASS"))
sys.exit(failed)
PY
