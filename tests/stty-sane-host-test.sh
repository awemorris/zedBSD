#!/bin/sh
# Host test of the sane operand of userland/base/stty/main.c.
#
#   sh tests/stty-sane-host-test.sh [WORKDIR]
#
# Cuts set_sane() and the tables of stty out of its source and the settings of
# a new terminal (tty_default_termios()) out of src/kern/tty/tty.c, and builds
# tests/stty-sane-host-test.c over them.  STTY_C and TTY_C name copies of the
# two sources to test.  The last line is `stty-sane-host-test: ok` or a failure
# line; the status is 0 when it passed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
WORK=${1:-$PWD/build/tmp/stty-sane}
STTY_C=${STTY_C:-userland/base/stty/main.c}
TTY_C=${TTY_C:-src/kern/tty/tty.c}
mkdir -p "$WORK" || exit 2
export WORK STTY_C TTY_C
/usr/bin/python3 -I - <<'PY' || { echo "stty-sane-host-test: FAIL (cannot cut the sources)"; exit 1; }
import os
import re
import sys

stty = open(os.environ["STTY_C"]).read()
tty = open(os.environ["TTY_C"]).read()
out = []


def cut(text, begin, end, what):
    """The text from begin to the end of the first end after it."""
    first = text.find(begin)
    if first < 0:
        print("no " + what)
        sys.exit(1)
    return text[first:text.index(end, first) + len(end)]


# The names the tables use.
for name in ("STTY_INPUT", "STTY_OUTPUT", "STTY_CONTROL", "STTY_LOCAL", "STTY_ERASE_DEFAULT"):
    out.append(re.search(r"^#define " + name + r" .*$", stty, re.M).group(0))
out.append(re.search(r"^#define TTY_VDISABLE .*$", tty, re.M).group(0))

# The tables and the two functions.
for name in ("stty_mode", "stty_character"):
    out.append(cut(stty, "struct " + name + " {\n", "\n};\n", "struct " + name))
for name in ("stty_mode stty_modes", "stty_character stty_characters"):
    out.append(cut(stty, "static const struct " + name + "[] = {\n", "\n};\n", name))
out.append(cut(stty, "static void\nset_sane(\n", "\n}\n", "set_sane"))
out.append(cut(tty, "static void\ntty_default_termios(\n", "\n}\n", "tty_default_termios"))

open(os.path.join(os.environ["WORK"], "extracted.h"), "w").write("\n".join(out) + "\n")
PY
cc -std=c99 -O1 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-DEXTRACTED="\"$WORK/extracted.h\"" -Iinclude \
	tests/stty-sane-host-test.c -o "$WORK/test" >"$WORK/build.log" 2>&1 ||
	{ cat "$WORK/build.log"; echo "stty-sane-host-test: FAIL (does not build)"; exit 1; }
timeout 60 "$WORK/test"
