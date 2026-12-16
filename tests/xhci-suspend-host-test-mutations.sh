#!/bin/sh
# Mutation check of tests/xhci-suspend-host-test.c.
#
#   sh tests/xhci-suspend-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# include/drivers/pci/pci-xhci-suspend.h; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/xhci-suspend-mut}
HEADER=include/drivers/pci/pci-xhci-suspend.h
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the header and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/drivers/pci"
	target="$WORK/$id/drivers/pci/pci-xhci-suspend.h"
	cp "$ROOT/$HEADER" "$target"
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/$HEADER" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=c99 -O1 -Wall -Wextra -I"$WORK/$id" -I"$ROOT/include" \
	    "$ROOT/tests/xhci-suspend-host-test.c" -o "$WORK/$id/test" \
	    >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: a bulk receive is waited for.
mutate M1 's/\tif \(bulk && input\)\n\t\treturn 0;\n//'
# M2: an interrupt transfer is waited for.
mutate M2 's/\tif \(interrupt\)\n\t\treturn 0;\n//'
# M3: a gated submission rings after the wait decided.
mutate M3 's/gated && !halted && idle_wait && waited_for/gated \&\& !halted \&\& waited_for/'
# M4: a gated submission rings in the wait whatever it is.
mutate M4 's/gated && !halted && idle_wait && waited_for/gated \&\& !halted \&\& idle_wait/'
# M5: a halted controller is rung outside a sleep.
mutate M5 's/if \(!gated && !halted\)/if (!gated)/'
# M6: a halted controller is rung in the wait.
mutate M6 's/gated && !halted && idle_wait && waited_for/gated \&\& idle_wait \&\& waited_for/'
# M7: the transfer and the operations change places.
mutate M7 's/(\tif \(counts->transfer != 0U\)\n\t\treturn DRV_XHCI_IDLE_BUSY_TRANSFER;\n)(\tif \(counts->operations != 0U\)\n\t\treturn DRV_XHCI_IDLE_BUSY_OPERATION;\n)/$2$1/'
# M8: the operations are not looked at.
mutate M8 's/\tif \(counts->operations != 0U\)\n\t\treturn DRV_XHCI_IDLE_BUSY_OPERATION;\n//'
# M9: the commands are not looked at.
mutate M9 's/\tif \(counts->commands != 0U\)\n\t\treturn DRV_XHCI_IDLE_BUSY_COMMAND;\n//'
# M10: the recoveries are not looked at.
mutate M10 's/\tif \(counts->recoveries != 0U\)\n\t\treturn DRV_XHCI_IDLE_BUSY_RECOVERY;\n//'
# M11: the completion dispatches are not looked at.
mutate M11 's/\tif \(counts->completions != 0U\)\n\t\treturn DRV_XHCI_IDLE_BUSY_COMPLETION;\n//'
# M12: the isochronous work is not looked at.
mutate M12 's/\tif \(counts->isoch != 0U\)\n\t\treturn DRV_XHCI_IDLE_BUSY_ISOCH;\n//'
# M13: the name of a transfer changes.
mutate M13 's/"a transfer"/"the transfer"/'

echo "$n mutations, $survived survived or did not apply"
[ "$survived" -eq 0 ]
