#!/bin/sh
# Mutation check of tests/usb-hub-power-host-test.c.
#
#   sh tests/usb-hub-power-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# include/drivers/usb/usb-hub-power.h; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/usb-hub-power-mut}
HEADER=include/drivers/usb/usb-hub-power.h
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the header
# and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/$(dirname -- "${HEADER#include/}")"
	target="$WORK/$id/${HEADER#include/}"
	cp "$ROOT/$HEADER" "$target"
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/$HEADER" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=c99 -O1 -Wall -Wextra -I"$WORK/$id" -I"$ROOT/include" \
	    "$ROOT/tests/usb-hub-power-host-test.c" -o "$WORK/$id/test" \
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

# M1: the power bit is taken to be bit 9 (the low speed bit).
mutate M1 's/USB_HUB_STATUS_POWER 0x0100U/USB_HUB_STATUS_POWER 0x0200U/'
# M2: the over-current bit is taken to be bit 2.
mutate M2 's/USB_HUB_STATUS_OVER_CURRENT 0x0008U/USB_HUB_STATUS_OVER_CURRENT 0x0004U/'
# M3: the sixth look still turns the power on.
mutate M3 's/port->tries >= USB_HUB_POWER_TRIES/port->tries > USB_HUB_POWER_TRIES/'
# M4: the tries are never forgotten.
mutate M4 's/\t\t\t\tport->tries = 0;\n\t\t\t\tport->held = 0;\n//'
# M5: the over-current report is not rearmed by power.
mutate M5 's/\t\tport->over_current_told = 0;\n//'
# M6: over-current is not recognised.
mutate M6 's/if \(\(status & USB_HUB_STATUS_OVER_CURRENT\) != 0\) \{/if (0) {/'
# M7: a port given up is tried again.
mutate M7 's/\tif \(port->given_up != 0\)\n\t\treturn USB_HUB_POWER_NONE;\n//'
# M8: a look without power does not restart the count of held looks.
mutate M8 's/\tport->held = 0;\n\n\t\/\* An over-current port/\n\t\/* An over-current port/'
# M9: an over-current port is reported on every look.
mutate M9 's/\t\t\tport->over_current_told = 1;\n//'
# M10: the tries are forgotten after four looks instead of five.
mutate M10 's/USB_HUB_POWER_HOLD 5U/USB_HUB_POWER_HOLD 4U/'
# M11: a give-up is not rearmed by power.
mutate M11 's/\t\tport->given_up = 0;\n//'
# M12: the give-up is never reported.
mutate M12 's/\t\tport->given_up = 1;\n\t\treturn USB_HUB_POWER_GIVE_UP;/\t\tport->given_up = 1;\n\t\treturn USB_HUB_POWER_NONE;/'

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
