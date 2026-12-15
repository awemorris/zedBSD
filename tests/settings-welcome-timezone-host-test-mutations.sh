#!/bin/sh
# Mutation check of tests/settings-welcome-timezone-host-test.sh.
#
#   sh tests/settings-welcome-timezone-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in Settings' welcome.c in place (the host
# build reads the tree), runs the test, and puts the file back (also when
# interrupted).  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line with the
# count; exits 1 if any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/welcome-timezone-mut}
SRC=userland/desktop/settings/welcome.c
survived=0
n=0
mkdir -p "$WORK"
cp "$ROOT/$SRC" "$WORK/welcome.c.orig"
trap 'cp "$WORK/welcome.c.orig" "$ROOT/$SRC"' EXIT INT TERM

# mutate ID PERL-EXPRESSION: applies the expression to welcome.c, runs the test, restores the file.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	cp "$WORK/welcome.c.orig" "$ROOT/$SRC"
	perl -0pi -e "$expr" "$ROOT/$SRC"
	if cmp -s "$WORK/welcome.c.orig" "$ROOT/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if (cd "$ROOT" && sh tests/settings-welcome-timezone-host-test.sh "$WORK/$id" >"$WORK/$id.log" 2>&1); then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id.log") checks failed)"
	fi
	cp "$WORK/welcome.c.orig" "$ROOT/$SRC"
}

# M1: the Time zone step is shown to everyone (a mutation must still compile: the test refuses a build that did not).
mutate M1 's/return administer;/return administer | 1;/'
# M2: the Time zone step is never shown.
mutate M2 's/return administer;/return administer \& 0;/'
# M3: the Time zone step comes before Languages.
mutate M3 's/WELCOME_STEP_WELCOME, WELCOME_STEP_LANGUAGES, WELCOME_STEP_TIMEZONE,/WELCOME_STEP_WELCOME, WELCOME_STEP_TIMEZONE, WELCOME_STEP_LANGUAGES,/'
# M4: the Time zone step's controls are no page's.
mutate M4 's/if \(step == WELCOME_STEP_TIMEZONE\)\n\t\treturn SE_PAGE_DATE_TIME;//'
# M5: the Time zone step has another word in the log.
mutate M5 's/"display", "timezone" \}/"display", "zone" }/'
# M6: the Time zone step draws no card.
mutate M6 's/return se_timezone_draw\(app, canvas, x, y \+ WELCOME_CARD_GAP, width\);/return y;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
