#!/bin/sh
# Host test of what control characters typed at a login leave on the screen.
#
#   sh tests/getty-control-echo-host-test.sh [WORKDIR]
#
# Cuts the local modes out of userland/base/getty/main.c and the functions
# that echo a byte and its erasure out of src/kern/tty/tty.c, and builds
# tests/getty-control-echo-host-test.c over them and the output processing of
# src/kern/tty.  The last line is
# `getty-control-echo: ok` or a failure line.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
WORK=${1:-$PWD/build/tmp/getty-control-echo}
mkdir -p "$WORK" || exit 2
export WORK
/usr/bin/python3 -I - <<'PY' || { echo "getty-control-echo: FAIL (cannot cut the sources)"; exit 1; }
import os
import re
import sys

text = open("src/kern/tty/tty.c").read()
getty = open("userland/base/getty/main.c").read()
out = []

# The assignment of the local modes, up to its semicolon.
modes = re.search(r"attributes\.c_lflag\s*=[^;]*;", getty)
if modes is None:
    print("getty sets no local modes")
    sys.exit(1)
out.append("#define GETTY_LOCAL_MODES " + " ".join(modes.group(0).split()))

# A definition starts at the type line before "name(" and ends at the first "}" in column 0.
for name in ("TTY_ECHO_MAX", "TTY_ECHO_RUBOUT_MAX"):
    match = re.search(r"^#define " + name + r" .*$", text, re.M)
    if match is None:
        print("no macro " + name)
        sys.exit(1)
    out.append(match.group(0))
for name in ("tty_input_index", "tty_edit_remove_last_locked", "tty_echo_append",
             "tty_echo_form", "tty_echo_character", "tty_echo_rub_out", "tty_edit_column",
             "tty_edit_remove_character_locked", "tty_edit_reprint_locked",
             "tty_edit_show_taken_back_locked"):
    begin = text.find("\n" + name + "(\n")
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
	-DEXTRACTED="\"$WORK/extracted.h\"" -Isrc -Iinclude \
	tests/getty-control-echo-host-test.c src/kern/tty/tty-output.c src/kern/tty/tty-column.c \
	-o "$WORK/test" >"$WORK/build.log" 2>&1 ||
	{ cat "$WORK/build.log"; echo "getty-control-echo: FAIL (does not build)"; exit 1; }
timeout 60 "$WORK/test"
