#!/bin/sh
# Mutation check of tests/usb-rtl815x-recover-host-test.c.
#
#   sh tests/usb-rtl815x-recover-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# include/drivers/usb/usb-rtl815x.h; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.  The unmutated header must PASS
# first.  No file of the tree is changed or removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/usb-rtl815x-recover-mut}
HEADER=include/drivers/usb/usb-rtl815x.h
mkdir -p "$WORK"
survived=0
n=0

# build_run INCLUDE-DIR OUT: builds the test with the header found in
# INCLUDE-DIR first and runs it; the status is the test's.
build_run() {
	cc -std=c99 -O1 -Wall -Wextra -fsanitize=address,undefined \
	    -I"$1" -I"$ROOT/include" "$ROOT/tests/usb-rtl815x-recover-host-test.c" \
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
	target="$WORK/$id/drivers/usb/usb-rtl815x.h"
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

# M1: a device that is gone is tried again.
mutate M1 's/\tif \(error == ENODEV\)\n\t\treturn DRV_USB_RTL815X_RECOVER_STOP_GONE;\n//'
# M2: any error but ENODEV is taken as gone.
mutate M2 's/if \(error == ENODEV\)/if (error != ENODEV)/'
# M3: a gone device is only noticed after the tries are used up.
mutate M3 's/\tif \(error == ENODEV\)\n\t\treturn DRV_USB_RTL815X_RECOVER_STOP_GONE;\n\n\t\/\* Tries used up. \*\/\n\tif \(tries >= DRV_USB_RTL815X_RECOVER_MAX_TRIES\)\n\t\treturn DRV_USB_RTL815X_RECOVER_RELINK;/\tif (tries >= DRV_USB_RTL815X_RECOVER_MAX_TRIES)\n\t\treturn DRV_USB_RTL815X_RECOVER_RELINK;\n\n\tif (error == ENODEV)\n\t\treturn DRV_USB_RTL815X_RECOVER_STOP_GONE;/'
# M4: the limit is removed (the tries never end).
mutate M4 's/\tif \(tries >= DRV_USB_RTL815X_RECOVER_MAX_TRIES\)\n\t\treturn DRV_USB_RTL815X_RECOVER_RELINK;\n//'
# M5: the limit is one too many.
mutate M5 's/tries >= DRV_USB_RTL815X_RECOVER_MAX_TRIES\)/tries > DRV_USB_RTL815X_RECOVER_MAX_TRIES)/'
# M6: the limit is one too few.
mutate M6 's/RECOVER_MAX_TRIES\t6U/RECOVER_MAX_TRIES\t5U/'
# M7: the limit is made larger.
mutate M7 's/RECOVER_MAX_TRIES\t6U/RECOVER_MAX_TRIES\t60U/'
# M8: the used up tries end as a gone device (no relink is asked).
mutate M8 's/\t\treturn DRV_USB_RTL815X_RECOVER_RELINK;\n\n\t\/\* Try again/\t\treturn DRV_USB_RTL815X_RECOVER_STOP_GONE;\n\n\t\/* Try again/'
# M9: a try that may pass ends as a relink.
mutate M9 's/\treturn DRV_USB_RTL815X_RECOVER_RETRY;\n\}/\treturn DRV_USB_RTL815X_RECOVER_RELINK;\n}/'

# M10: a refused request is taken as asked.
mutate M10 's/\tif \(result == 0\)\n\t\treturn DRV_USB_RTL815X_RELINK_ASKED;\n\tif \(result == ENODEV\)\n\t\treturn DRV_USB_RTL815X_RELINK_GONE;\n\treturn DRV_USB_RTL815X_RELINK_REFUSED;/\treturn DRV_USB_RTL815X_RELINK_ASKED;/'
# M11: an asked request is taken as refused.
mutate M11 's/if \(result == 0\)/if (result != 0)/'
# M12: only a not supported request is taken as refused.
mutate M12 's/if \(result == 0\)/if (result != ENOTSUP)/'
# M13: the tries are never slowed.
mutate M13 's/\tif \(tries >= DRV_USB_RTL815X_RECOVER_MAX_TRIES\)\n\t\treturn DRV_USB_RTL815X_RECOVER_SLOW_MS;\n//'
# M14: the slow interval is the fast one.
mutate M14 's/RECOVER_SLOW_MS\t\t60000U/RECOVER_SLOW_MS\t\t5000U/'
# M15: the slowing comes one try late.
mutate M15 's/if \(tries >= DRV_USB_RTL815X_RECOVER_MAX_TRIES\)\n\t\treturn DRV_USB_RTL815X_RECOVER_SLOW_MS;/if (tries > DRV_USB_RTL815X_RECOVER_MAX_TRIES)\n\t\treturn DRV_USB_RTL815X_RECOVER_SLOW_MS;/'
# M16: the fast interval is changed.
mutate M16 's/RECOVER_MS\t\t5000U/RECOVER_MS\t\t1000U/'

# M17: a device that is going away is taken as refused (the tries go on).
mutate M17 's/\tif \(result == ENODEV\)\n\t\treturn DRV_USB_RTL815X_RELINK_GONE;\n//'
# M18: a device that is going away is taken as asked.
mutate M18 's/(if \(result == ENODEV\)\n\t\treturn )DRV_USB_RTL815X_RELINK_GONE;/$1DRV_USB_RTL815X_RELINK_ASKED;/'
# M19: every refusal is taken as gone.
mutate M19 's/\treturn DRV_USB_RTL815X_RELINK_REFUSED;\n\}/\treturn DRV_USB_RTL815X_RELINK_GONE;\n}/'
# M20: any error is taken as gone before the others are looked at.
mutate M20 's/if \(result == ENODEV\)/if (result != 0)/'

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
