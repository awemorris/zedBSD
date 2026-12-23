#!/bin/sh
# Mutation check of tests/titlebar-policy-host-test.c.
#
#   sh tests/titlebar-policy-host-test-mutations.sh [WORKDIR]
#
# Each M mutation changes one thing in a copy of
# userland/desktop/wayland/titlebar-policy.h; the test must FAIL for it.
# Each W check looks at userland/desktop/wayland/titlebar-shell.c, whose
# wiring the test does not run: no ground may be made white by hand, and
# the pending request must go through the verdict.  Prints `Mn: KILLED` or
# `Mn: SURVIVED`, `Wn: OK` or `Wn: FAILED` and a last line with the count;
# exits 1 if any survived, did not apply or did not build.  The directories
# under WORKDIR are reused, never removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/titlebar-policy-mut}
DIR=userland/desktop/wayland
SRC=$DIR/titlebar-policy.h
COLORS=userland/desktop/artwork/theme-colors.h
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the header and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/$DIR" "$WORK/$id/userland/desktop/artwork" "$WORK/$id/tests"
	cp "$ROOT/$COLORS" "$WORK/$id/$COLORS"
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	cp "$ROOT/tests/titlebar-policy-host-test.c" "$WORK/$id/tests/titlebar-policy-host-test.c"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -I"$WORK/$id/$DIR" \
	    "$WORK/$id/tests/titlebar-policy-host-test.c" -o "$WORK/$id/test" -lm \
	    >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# wire ID DESCRIPTION COMMAND: the command must succeed.
wire() {
	id=$1
	what=$2
	shift 2
	n=$((n + 1))
	if "$@"; then
		echo "$id: OK ($what)"
	else
		echo "$id: FAILED ($what)"
		survived=$((survived + 1))
	fi
}

# M1: a docked window in the dark appearance gets the colour that is turned over.
mutate M1 's/if \(keep_colours == 0U\)/if (1)/'
# M2: the dark appearance is the black even where the glass turns it over.
mutate M2 's/if \(keep_colours == 0U\)/if (0)/'
# M3: the light appearance's docked window is black as well.
mutate M3 's/if \(dark == 0\)/if (dark == 0 \&\& keep_colours == 0U)/'
# M4: the opacity is lost.
mutate M4 's/ground\[3\] = alpha;/ground[3] = 1.0f;/'
# M5: a window that lost the keyboard keeps its request instead of dropping it.
mutate M5 's/if \(had_keyboard != 0U\)\n\t\treturn KWL_TITLEBAR_FOCUS_DROP;/if (had_keyboard != 0U)\n\t\treturn KWL_TITLEBAR_FOCUS_KEEP;/'
# M6: a new window's request is dropped before it has the keyboard.
mutate M6 's/return KWL_TITLEBAR_FOCUS_KEEP;\n\}/return KWL_TITLEBAR_FOCUS_DROP;\n}/'
# M7: a request runs without the keyboard.
mutate M7 's/if \(has_keyboard != 0\)\n\t\treturn KWL_TITLEBAR_FOCUS_RUN;/if (has_keyboard != 0 || had_keyboard != 0U)\n\t\treturn KWL_TITLEBAR_FOCUS_RUN;/'
# M8: a window with the keyboard is dropped when it had it before.
mutate M8 's/if \(has_keyboard != 0\)\n\t\treturn KWL_TITLEBAR_FOCUS_RUN;/if (has_keyboard != 0 \&\& had_keyboard == 0U)\n\t\treturn KWL_TITLEBAR_FOCUS_RUN;/'

SHELL_SRC=$ROOT/$DIR/titlebar-shell.c
wire W1 "no ground made white by hand" sh -c "! grep -E '(ground|pill)\[0\] = 1\.0f;' '$SHELL_SRC'"
wire W2 "the request goes through the verdict" grep -q 'kwl_titlebar_focus_verdict(has_keyboard, model->keyboard_seen)' "$SHELL_SRC"
wire W3 "the request is carried out without raising" grep -q 'model->focus_mode, 0U);' "$SHELL_SRC"
wire W4 "a click raises" sh -c "test \$(grep -c 'shell_focus(server, [a-z>-]*, control, [01]U, 1U);' '$SHELL_SRC') -eq 3"

echo "mutations and checks: $n, not killed: $survived"
test "$survived" -eq 0
