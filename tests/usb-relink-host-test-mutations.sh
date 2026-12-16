#!/bin/sh
# Mutation check of tests/usb-relink-host-test.c.
#
#   sh tests/usb-relink-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# include/drivers/usb/usb-relink.h; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.  The unmutated header must PASS
# first.  No file of the tree is changed or removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/usb-relink-mut}
HEADER=include/drivers/usb/usb-relink.h
mkdir -p "$WORK"
survived=0
n=0

# build_run INCLUDE-DIR OUT: builds the test with the header found in
# INCLUDE-DIR first and runs it; the status is the test's.
build_run() {
	cc -std=c99 -O1 -Wall -Wextra -fsanitize=address,undefined \
	    -I"$1" -I"$ROOT/include" "$ROOT/tests/usb-relink-host-test.c" \
	    -o "$2/test" >"$2/build.log" 2>&1 || return 2
	timeout 60 "$2/test" >"$2/run.log" 2>&1
}

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the header
# and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/drivers/usb"
	target="$WORK/$id/drivers/usb/usb-relink.h"
	cp "$ROOT/$HEADER" "$target"
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/$HEADER" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	build_run "$WORK/$id" "$WORK/$id"
	status=$?
	if [ "$status" -eq 2 ]; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif [ "$status" -eq 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

mkdir -p "$WORK/base"
build_run "$ROOT/include" "$WORK/base" || {
	echo "unmutated header fails"
	cat "$WORK/base/build.log" "$WORK/base/run.log"
	exit 1
}

# M1: the limit is removed (every request is made).
mutate M1 's/\tif \(state->count >= DRV_USB_RELINK_MAX\) \{\n\t\tstate->given_up = 1U;\n\t\treturn DRV_USB_RELINK_GIVE_UP;\n\t\}\n//'
# M2: the limit is one too many.
mutate M2 's/state->count >= DRV_USB_RELINK_MAX\)/state->count > DRV_USB_RELINK_MAX)/'
# M3: the limit is one too few.
mutate M3 's/define DRV_USB_RELINK_MAX 3U/define DRV_USB_RELINK_MAX 2U/'
# M4: the give up is not remembered (the next request is made again).
mutate M4 's/\t\tstate->given_up = 1U;\n\t\treturn DRV_USB_RELINK_GIVE_UP;/\t\treturn DRV_USB_RELINK_GIVE_UP;/'
# M5: the window never ends.
mutate M5 's/\tif \(state->count != 0U &&\n\t    now_ms - state->window_start_ms >= DRV_USB_RELINK_WINDOW_MS\)\n\t\tstate->count = 0U;\n//'
# M6: a window one millisecond short of its length has already ended.
mutate M6 's/>= DRV_USB_RELINK_WINDOW_MS\)\n/>= DRV_USB_RELINK_WINDOW_MS - 1U)\n/'
# M7: a window of full length has not ended yet.
mutate M7 's/now_ms - state->window_start_ms >= DRV_USB_RELINK_WINDOW_MS/now_ms - state->window_start_ms > DRV_USB_RELINK_WINDOW_MS/'
# M8: a window ends only when the age passes twice its length.
mutate M8 's/now_ms - state->window_start_ms >= DRV_USB_RELINK_WINDOW_MS\)/now_ms - state->window_start_ms >= 2U * DRV_USB_RELINK_WINDOW_MS)/'
# M9: a new window does not restart its start time.
mutate M9 's/\tif \(state->count == 0U\)\n\t\tstate->window_start_ms = now_ms;\n//'
# M10: a request does not expect its own change.
mutate M10 's/\tstate->count\+\+;\n\tstate->pending = 1U;/\tstate->count++;/'
# M11: the change a relink caused is not taken (it counts as a real one).
mutate M11 's/\tif \(state->pending != 0U\) \{\n\t\tstate->pending = 0U;\n\t\treturn;\n\t\}\n//'
# M12: the relink'"'"'s own change is taken but stays pending.
mutate M12 's/\t\tstate->pending = 0U;\n\t\treturn;\n\t\}\n\n\t\/\* Any other/\t\treturn;\n\t}\n\n\t\/* Any other/'
# M13: a real change does not begin the count again.
mutate M13 's/\t\/\* Any other change is a new device: the count begins again. \*\/\n\tstate->count = 0U;\n//'
# M14: a real change does not take the give up away.
mutate M14 's/\tstate->window_start_ms = 0U;\n\tstate->given_up = 0U;\n\}/\tstate->window_start_ms = 0U;\n}/'
# M15: a port with nothing connected does not begin the count again.
mutate M15 's/\tif \(connected == 0U\) \{\n\t\tstate->count = 0U;/\tif (connected == 0U) {/'
# M16: a port with nothing connected does not take the give up away.
mutate M16 's/\t\tstate->given_up = 0U;\n\t\tstate->pending = 0U;\n\t\treturn;/\t\tstate->pending = 0U;\n\t\treturn;/'
# M17: a port with nothing connected keeps a pending relink.
mutate M17 's/\t\tstate->given_up = 0U;\n\t\tstate->pending = 0U;\n\t\treturn;/\t\tstate->given_up = 0U;\n\t\treturn;/'
# M18: a look with no change counts as a change.
mutate M18 's/\tif \(connection_changed == 0U\)\n\t\treturn;\n//'
# M19: a port that was given up is not refused (it is given up again each time).
mutate M19 's/\tif \(state->given_up != 0U\)\n\t\treturn DRV_USB_RELINK_REFUSED;\n//'

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
