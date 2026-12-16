#!/bin/sh
# Mutation check of tests/usb-net-recovery-host-test.c.
#
#   sh tests/usb-net-recovery-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# include/drivers/usb/usb-net-recovery.h; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/usb-net-recovery-mut}
HEADER=include/drivers/usb/usb-net-recovery.h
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
	    "$ROOT/tests/usb-net-recovery-host-test.c" -o "$WORK/$id/test" \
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

# M1: a busy core is a stopped adapter.
mutate M1 's/\tif \(error == EBUSY\)\n\t\treturn DRV_USB_NET_REFUSAL_WAIT;\n//'
# M2: a controller with no room is a stopped adapter.
mutate M2 's/\tif \(error == ENOBUFS\)\n\t\treturn DRV_USB_NET_REFUSAL_WAIT;\n//'
# M3: an interface going down is a stopped adapter.
mutate M3 's/\tif \(error == ENETDOWN\)\n\t\treturn DRV_USB_NET_REFUSAL_DOWN;\n//'
# M4: a second ask moves the due time to now.
mutate M4 's/(\trecovery->asked = 1;\n)/\trecovery->due = now;\n$1/'
# M5: an ask is not recorded.
mutate M5 's/\trecovery->asked = 1;\n//'
# M6: a recovery goes on after the interface went down.
mutate M6 's/\tif \(open_wanted == 0\) \{\n\t\tdrv_usb_net_recovery_reset\(recovery\);\n\t\treturn 0;\n\t\}\n//'
# M7: an attempt is not due at exactly the due tick.
mutate M7 's/if \(now < recovery->due\)\n\t\treturn 0;/if (now <= recovery->due)\n\t\treturn 0;/'
# M8: an attempt does not clear the ask that started it.
mutate M8 's/\trecovery->asked = 0;\n(\n\t\/\* Counts)/$1/'
# M9: a success ends the recovery even when it was asked for again.
mutate M9 's/error == 0 && recovery->asked == 0/error == 0/'
# M10: a failed attempt does not push the next one back.
mutate M10 's/recovery->due = now \+ interval;/recovery->due = now;/'
# M11: the due time wraps instead of stopping at the top.
mutate M11 's/\tif \(interval > UINT64_MAX - now\)\n\t\trecovery->due = UINT64_MAX;\n\telse\n\t//'
# M12: every eighth attempt is told.
mutate M12 's/tries % DRV_USB_NET_RECOVERY_TELL_EVERY == 0/tries % 8U == 0/'
# M13: the first attempt is not told.
mutate M13 's/\tif \(tries == 1\)\n\t\treturn 1;\n//'
# M14: the attempt count wraps instead of stopping at the top.
mutate M14 's/\tif \(recovery->tries < UINT_MAX\)\n\t\trecovery->tries\+\+;/\trecovery->tries++;/'
# M15: an interface that went down leaves the recovery wanted.
mutate M15 's/(\tif \(open_wanted == 0\) \{\n)\t\tdrv_usb_net_recovery_reset\(recovery\);/$1\t\trecovery->tries = 0;/'
# M16: the pause between attempts is one second.
mutate M16 's/DRV_USB_NET_RECOVERY_MS 5000U/DRV_USB_NET_RECOVERY_MS 1000U/'

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
