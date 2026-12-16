#!/bin/sh
# Mutation check of tests/kl-slider-held-host-test.c.
#
#   sh tests/kl-slider-held-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of libkeiland's widgets.c; the
# test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last
# line with the count; exits 1 if any mutation survived, did not apply or
# did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/kl-slider-held-mut}
SRC=userland/desktop/libkeiland/ui/widgets.c
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of widgets.c and runs the test on it.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir"
	cp "$ROOT/$SRC" "$dir/widgets.c"
	perl -0pi -e "$expr" "$dir/widgets.c"
	if cmp -s "$ROOT/$SRC" "$dir/widgets.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! (cd "$ROOT" && KL_WIDGETS_C=$dir/widgets.c sh tests/kl-slider-held-host-test.sh "$dir/out") >"$dir/run.log" 2>&1; then
		if grep -q '^FAIL (build)' "$dir/run.log"; then
			echo "$id: DID NOT BUILD"
			survived=$((survived + 1))
		else
			echo "$id: KILLED"
		fi
	else
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	fi
}

# M1: the pointer moves the value though KL_SLIDER_HELD is set.
mutate M1 's/if \(!held && \(state/if ((state/'
# M2: the keys move the value though KL_SLIDER_HELD is set.
mutate M2 's/\t\tif \(held\)\n\t\t\tcontinue;\n//'
# M3: a slider with KL_SLIDER_HELD makes no record (no hover, no focus).
mutate M3 's/(\tif \(enabled\)\n\t\tstate = keiui_ui_widget\(ui, id, 0U, rect, KEIUI_FOCUSABLE \| KEIUI_DRAGGABLE\))/\tif (enabled \&\& (flags \& KL_SLIDER_HELD) == 0U)\n\t\tstate = keiui_ui_widget(ui, id, 0U, rect, KEIUI_FOCUSABLE | KEIUI_DRAGGABLE)/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
