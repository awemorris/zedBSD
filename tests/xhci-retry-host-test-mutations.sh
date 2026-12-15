#!/bin/sh
# Mutation check of tests/xhci-retry-host-test.c.
#
#   sh tests/xhci-retry-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# include/drivers/pci/pci-xhci-retry.h; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/xhci-retry-mut}
HEADER=include/drivers/pci/pci-xhci-retry.h
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the header and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/drivers/pci"
	target="$WORK/$id/drivers/pci/pci-xhci-retry.h"
	cp "$ROOT/$HEADER" "$target"
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/$HEADER" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=c99 -O1 -Wall -Wextra -I"$WORK/$id" -I"$ROOT/include" \
	    "$ROOT/tests/xhci-retry-host-test.c" -o "$WORK/$id/test" \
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

# M1: the limit goes to 4.
mutate M1 's/DRV_XHCI_SOFT_RETRY_MAX 3U/DRV_XHCI_SOFT_RETRY_MAX 4U/'
# M2: the limit is off by one (a fourth retry in a row is allowed).
mutate M2 's/input->errors >= DRV_XHCI_SOFT_RETRY_MAX/input->errors > DRV_XHCI_SOFT_RETRY_MAX/'
# M3: a device below a transaction translator is retried.
mutate M3 's/\tif \(input->tt\)\n\t\treturn DRV_XHCI_ERROR_HALT;\n//'
# M4: an endpoint with streams is retried.
mutate M4 's/\tif \(input->streams\)\n\t\treturn DRV_XHCI_ERROR_HALT;\n//'
# M5: Babble is retried too.
mutate M5 's/if \(input->code != DRV_XHCI_COMPLETION_TRANSACTION\)/if (input->code != DRV_XHCI_COMPLETION_TRANSACTION \&\&\n\t    input->code != DRV_XHCI_COMPLETION_BABBLE)/'
# M6: the last quirk id is dropped.
mutate M6 's/\tif \(vendor == 0x1022U && device == 0x43bbU\)\n\t\treturn 1;\n//'
# M7: the connection change bit is not looked at.
mutate M7 's/\tif \(\(portsc & DRV_XHCI_RETRY_PORTSC_CSC\) != 0\)\n\t\treturn DRV_XHCI_RETRY_PORT_GONE;\n//'
# M8: a port that is not enabled is not gone.
mutate M8 's/\tif \(\(portsc & DRV_XHCI_RETRY_PORTSC_PED\) == 0\)\n\t\treturn DRV_XHCI_RETRY_PORT_GONE;\n//'
# M9: an Inactive link is retried.
mutate M9 's/\tcase DRV_XHCI_LINK_RECOVERY:\n/\tcase DRV_XHCI_LINK_RECOVERY:\n\tcase DRV_XHCI_LINK_INACTIVE:\n/'
# M10: TSP is bit 8.
mutate M10 's/DRV_XHCI_TRB_TSP 0x00000200U/DRV_XHCI_TRB_TSP 0x00000100U/'
# M11: a halt being published is refused as not running.
mutate M11 's/(if \(halt_publishing\)\n\t\treturn )DRV_XHCI_SUBMIT_HALTED;/$1DRV_XHCI_SUBMIT_NOT_RUNNING;/'
# M12: a pending retry is refused as not running.
mutate M12 's/(if \(retry_pending\)\n\t\treturn )DRV_XHCI_SUBMIT_BUSY;/$1DRV_XHCI_SUBMIT_NOT_RUNNING;/'
# M13: a success does not start the count again.
mutate M13 's/\tif \(code == 1U\)\n\t\treturn 0;\n\tif \(code == 13U\)\n\t\treturn 0;\n//'
# M14: a gated sleep lets the retries run without waiting for idle.
mutate M14 's/if \(gated && idle_wait\)/if (gated)/'
# M15: an error that leaves the endpoint Running halts it (resets one side only).
mutate M15 's/\tif \(!halts\)\n/\tif (!halts && input->code != 2U)\n/'
# M16: a missing worker is ignored.
mutate M16 's/\tif \(!input->worker_ready\)\n\t\treturn DRV_XHCI_ERROR_HALT;\n//'

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
