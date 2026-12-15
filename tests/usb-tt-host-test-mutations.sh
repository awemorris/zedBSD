#!/bin/sh
# Mutation check of tests/usb-tt-host-test.c.
#
#   sh tests/usb-tt-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# include/drivers/usb/usb-tt.h; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/usb-tt-mut}
HEADER=include/drivers/usb/usb-tt.h
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION [HEADER]: applies the expression to a copy of a
# header (usb-tt.h unless HEADER is given) and runs the test.
mutate() {
	id=$1
	expr=$2
	header=${3:-$HEADER}
	n=$((n + 1))
	mkdir -p "$WORK/$id/$(dirname -- "${header#include/}")"
	target="$WORK/$id/${header#include/}"
	cp "$ROOT/$header" "$target"
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/$header" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=c99 -O1 -Wall -Wextra -I"$WORK/$id" -I"$ROOT/include" \
	    "$ROOT/tests/usb-tt-host-test.c" -o "$WORK/$id/test" \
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

# M1: the direction is bit 14.
mutate M1 's/value \|= 0x8000U;/value |= 0x4000U;/'
# M2: the address is shifted by 5.
mutate M2 's/\(bus_address & 127U\) << 4/(bus_address & 127U) << 5/'
# M3: a bulk endpoint is typed 3 (interrupt).
mutate M3 's/DRV_USB_TT_TYPE_BULK 2U/DRV_USB_TT_TYPE_BULK 3U/'
# M4: the index ignores a multiple-TT hub.
mutate M4 's/\tif \(multi_tt != 0\)\n\t\treturn \(uint16_t\)port;\n//'
# M5: a STALL is cleared too.
mutate M5 's/if \(latch != DRV_USB_HALT_ERROR\)/if (latch == DRV_USB_HALT_NONE)/'
# M6: an interrupt endpoint is cleared too.
mutate M6 's/\tif \(bulk_or_control == 0\)\n\t\treturn 0;\n//'
# M7: a high-speed device is cleared too.
mutate M7 's/\tif \(slow_device == 0\)\n\t\treturn 0;\n//'
# M8: the farthest high-speed ancestor is chosen.
mutate M8 's/\t\tif \(high_speed\[position\] != 0\) \{\n\t\t\t\*index = position;\n\t\t\treturn 1;\n\t\t\}/\t\tif (high_speed[position] != 0) {\n\t\t\t*index = position;\n\t\t\tif (position + 1U == depth)\n\t\t\t\treturn 1;\n\t\t}/'
# M9: the index is off by one.
mutate M9 's/\*index = position;/*index = position + 1U;/'
# M10: the error latch is ignored in favour of nothing.
mutate M10 's/\tif \(hcd_halted != 0\)\n\t\treturn DRV_USB_HALT_ERROR;\n//'
# M11: a device not behind a translator is cleared too.
mutate M11 's/\tif \(behind_tt == 0\)\n\t\treturn 0;\n//'
# M12: an error wins over a STALL.
mutate M12 's/\tif \(stall != 0\)\n\t\treturn DRV_USB_HALT_STALL;\n//'
# M13: the class request type is wrong.
mutate M13 's/DRV_USB_HUB_REQUEST_TYPE_PORT 0x23U/DRV_USB_HUB_REQUEST_TYPE_PORT 0xa3U/'
# M14: the request number is wrong.
mutate M14 's/DRV_USB_HUB_CLEAR_TT_BUFFER 8U/DRV_USB_HUB_CLEAR_TT_BUFFER 9U/'
# M15: the address is read from the wrong byte.
mutate M15 's/\*address = \(unsigned\)\(word3 & 0xffU\);/*address = (unsigned)((word3 >> 8) & 0xffU);/' include/drivers/pci/pci-xhci-control.h
# M16: a disabled slot has an address.
mutate M16 's/\tif \(state < 1U \|\| state > 3U\)\n\t\treturn 0;\n//' include/drivers/pci/pci-xhci-control.h
# M17: a reserved slot state has an address.
mutate M17 's/state > 3U/state > 4U/' include/drivers/pci/pci-xhci-control.h

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
