#!/bin/sh
# Host test of how the text layer draws the bytes of terminal output.
#
#   sh tests/text-draw-character-host-test.sh [ROOT]
#
# Cuts kern_text_draw() and the state it keeps out of
# src/kern/tty/text-display.c and builds tests/text-draw-character-host-test.c
# over them.
#
# Environment: TEXT_DISPLAY_C names a copy of text-display.c to test and WORK a
# directory for the build.  The last line is
# `text-draw-character-host-test: ok` or a failure line.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
TEXT_DISPLAY_C=${TEXT_DISPLAY_C:-$ROOT/src/kern/tty/text-display.c}
WORK=${WORK:-$ROOT/build/tmp/text-draw-character-host}
mkdir -p "$WORK" || exit 2

fail() {
	echo "text-draw-character-host-test: FAIL ($1)"
	exit 1
}

# The state, then the function from its type line to the closing brace.
grep '^static struct tty_column text_character;$' "$TEXT_DISPLAY_C" >"$WORK/body.inc"
awk '
	$0 == "void" { held = $0; next }
	held != "" && $0 == "kern_text_draw(" { print held; held = ""; on = 1 }
	held != "" { held = "" }
	on { print }
	on && /^}$/ { exit }
' "$TEXT_DISPLAY_C" >>"$WORK/body.inc"
grep -q '^kern_text_draw($' "$WORK/body.inc" || fail "cannot cut the function out of text-display.c"

cc -std=c99 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -I"$ROOT/src" -I"$ROOT/include" \
    -DTEXT_DRAW_BODY="\"$WORK/body.inc\"" \
    "$ROOT/tests/text-draw-character-host-test.c" "$ROOT/src/kern/tty/tty-column.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1 ||
	{ cat "$WORK/build.log"; fail "does not build"; }
timeout 60 "$WORK/test"
