#!/bin/sh
# Mutation check of tests/xhci-port-resume-host-test.c.
#
#   sh tests/xhci-port-resume-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# include/drivers/pci/pci-xhci-control.h; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/xhci-port-resume-mut}
HEADER=include/drivers/pci/pci-xhci-control.h
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the header and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/drivers/pci"
	target="$WORK/$id/drivers/pci/pci-xhci-control.h"
	cp "$ROOT/$HEADER" "$target"
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/$HEADER" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=c99 -O1 -Wall -Wextra -I"$WORK/$id" -I"$ROOT/include" \
	    "$ROOT/tests/xhci-port-resume-host-test.c" -o "$WORK/$id/test" \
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

# M1: a USB 3 link has 20 ms to leave U3.
mutate M1 's/DRV_XHCI_U3_EXIT_MS\t500U/DRV_XHCI_U3_EXIT_MS\t20U/'
# M2: a port with no connection is not lost.
mutate M2 's/\tif \(\(portsc & DRV_XHCI_PORTSC_CCS\) == 0\)\n\t\treturn 1;\n//'
# M3: a connection change is not looked at.
mutate M3 's/\tif \(\(portsc & DRV_XHCI_PORTSC_CSC\) != 0\)\n\t\treturn 1;\n\treturn 0;/\treturn 0;/'
# M4: a USB 2 port in U3 is told U0 with no Resume signal.
mutate M4 's/(state->deadline_ms = now_ms \+ DRV_XHCI_RESUME_SIGNAL_MS \+\n\t\t    DRV_XHCI_TICK_MS;\n\t\treturn )DRV_XHCI_RESUME_STEP_WRITE_RESUME;/$1DRV_XHCI_RESUME_STEP_WRITE_U0;/'
# M5: the value written to PORTSC keeps the enable bit.
mutate M5 's/0x0e00c3e0U/0x0e00c3e2U/'
# M6: a USB 3 port in U1 is not usable.
mutate M6 's/\tif \(super && link == DRV_XHCI_LINK_U1\)\n\t\treturn 1;\n//'
# M7: a USB 3 port in U2 is not usable.
mutate M7 's/\tif \(super && link == DRV_XHCI_LINK_U2\)\n\t\treturn 1;\n//'
# M8: a USB 3 device that began to wake the link is told U0.
mutate M8 's/(state->deadline_ms = now_ms \+ DRV_XHCI_U3_EXIT_MS;\n\t\treturn )DRV_XHCI_RESUME_STEP_NONE;/$1DRV_XHCI_RESUME_STEP_WRITE_U0;/'
# M9: an Inactive link is waited for.
mutate M9 's/\tcase DRV_XHCI_LINK_INACTIVE:\n\tcase DRV_XHCI_LINK_POLLING:/\tcase DRV_XHCI_LINK_POLLING:/'
# M10: the 500 ms boundary is one late.
mutate M10 's/(A link that does not come back in time is lost. \*\/\n\tif \(now_ms )>=/$1>/'
# M11: a USB 2 device has no recovery time.
mutate M11 's/DRV_XHCI_RESUME_RECOVERY_MS\t10U/DRV_XHCI_RESUME_RECOVERY_MS\t0U/'
# M12: an Inactive link is given a hot reset.
mutate M12 's/\tif \(link == DRV_XHCI_LINK_INACTIVE\)\n\t\treturn DRV_XHCI_PORT_RESET_WARM;\n//'
# M13: a Compliance link is given a hot reset.
mutate M13 's/\tif \(link == DRV_XHCI_LINK_COMPLIANCE\)\n\t\treturn DRV_XHCI_PORT_RESET_WARM;\n//'
# M14: a warm reset completion without PRC is not recognized.
mutate M14 's/\(\(portsc & DRV_XHCI_PORTSC_PRC\) == 0 &&\n\t    \(portsc & DRV_XHCI_PORTSC_WRC\) == 0\)/((portsc \& DRV_XHCI_PORTSC_PRC) == 0)/'
# M15: the warm reset after a failed hot reset is repeated.
mutate M15 's/\tif \(warm_done\)\n\t\treturn 0;\n//'
# M16: a USB 2 port is given a warm reset.
mutate M16 's/\tif \(!super\)\n\t\treturn 0;\n//'
# M17: the warm reset value does not start the warm reset.
mutate M17 's/ \|\n\t    DRV_XHCI_PORTSC_WPR;/;/'
# M18: the CRCR pointer is not put on 64 bytes.
mutate M18 's/\tpointer &= ~\(uint64_t\)0x3fU;\n//'
# M19: the CRCR value loses the cycle state.
mutate M19 's/return pointer \| \(uint64_t\)\(cycle & 1U\);/return pointer;/'
# M20: the command ring is not emptied.
mutate M20 's/\tfor \(offset = 0; offset < bytes; offset\+\+\)\n\t\tbytes_pointer\[offset\] = 0;\n//'
# M21: the next command is not put at the top.
mutate M21 's/\t\*enqueue = 0;\n//'
# M22: the cycle state is not one.
mutate M22 's/\t\*cycle = 1;\n/\t*cycle = 0;\n/'
# M23: a port that is not enabled but in U0 is taken as back.
mutate M23 's/(\t\tstate->phase = DRV_XHCI_RESUME_PHASE_END;\n\t\tif \(\(portsc & DRV_XHCI_PORTSC_PED\) != 0\)\n\t\t\treturn DRV_XHCI_RESUME_STEP_DONE;\n\t\t)return DRV_XHCI_RESUME_STEP_LOST;/$1return DRV_XHCI_RESUME_STEP_DONE;/'
# M24: a USB 2 port in U2 is usable.
mutate M24 's/\tif \(super && link == DRV_XHCI_LINK_U2\)/\tif (link == DRV_XHCI_LINK_U2)/'
# M25: the Resume signal ends one millisecond late.
mutate M25 's/(if \(now_ms )>=( state->deadline_ms\) \{\n\t\t\tstate->phase = DRV_XHCI_RESUME_PHASE_EXIT;)/$1>$2/'
# M26: the U3 entry wait is 20 ms.
mutate M26 's/DRV_XHCI_U3_ENTRY_MS\t100U/DRV_XHCI_U3_ENTRY_MS\t20U/'
# M27: a port in U0 that never left is not done at the start.
mutate M27 's/(\tif \(\(portsc & DRV_XHCI_PORTSC_PED\) != 0 &&\n\t    drv_xhci_link_usable\(super, link\)\) \{\n\t\tstate->phase = DRV_XHCI_RESUME_PHASE_END;\n\t\treturn )DRV_XHCI_RESUME_STEP_DONE;/$1DRV_XHCI_RESUME_STEP_NONE;/'
# M28: a USB 2 device already signalling Resume is told Resume again.
mutate M28 's/(link == DRV_XHCI_LINK_RESUME\) \{\n\t\tstate->phase = DRV_XHCI_RESUME_PHASE_SIGNAL;\n\t\tstate->deadline_ms = now_ms \+ DRV_XHCI_RESUME_SIGNAL_MS \+\n\t\t    DRV_XHCI_TICK_MS;\n\t\treturn )DRV_XHCI_RESUME_STEP_NONE;/$1DRV_XHCI_RESUME_STEP_WRITE_RESUME;/'
# M29: the time after the U0 write of a USB 2 port is not 20 ms.
mutate M29 's/DRV_XHCI_RESUME_EXIT_MS\t20U/DRV_XHCI_RESUME_EXIT_MS\t5U/'
# M30: the warm reset is tried for a port whose device is gone.
mutate M30 's/\tif \(\(portsc & DRV_XHCI_PORTSC_PR\) == 0 &&\n\t    \(portsc & DRV_XHCI_PORTSC_CCS\) == 0\)\n\t\treturn 0;\n\treturn 1;/\treturn 1;/'

# M31: the reset is judged while PR is still set.
mutate M31 's/\t\/\* The reset is still running: the connection bits are not read yet. \*\/\n\tif \(\(portsc & DRV_XHCI_PORTSC_PR\) != 0\)\n\t\treturn DRV_XHCI_PORT_RESET_WAIT;\n//'
# M32: a connection change is never tolerated, even by a warm reset.
mutate M32 's/if \(!lenient && \(portsc & DRV_XHCI_PORTSC_CSC\) != 0\)/if ((portsc \& DRV_XHCI_PORTSC_CSC) != 0)/'
# M33: a port with no connection after the reset is waited for.
mutate M33 's/\tif \(\(portsc & DRV_XHCI_PORTSC_CCS\) == 0\)\n\t\treturn DRV_XHCI_PORT_RESET_DISCONNECTED;/\tif ((portsc \& DRV_XHCI_PORTSC_CCS) == 0)\n\t\treturn DRV_XHCI_PORT_RESET_WAIT;/'
# M34: a reset that ended without an enabled port is waited for to the end of the time.
mutate M34 's/\t\treturn DRV_XHCI_PORT_RESET_FAILED;\n\treturn DRV_XHCI_PORT_RESET_SUCCESS;/\t\treturn DRV_XHCI_PORT_RESET_WAIT;\n\treturn DRV_XHCI_PORT_RESET_SUCCESS;/'
# M35: a reset is a success without looking at the enable and the link.
mutate M35 's/\tif \(\(portsc & DRV_XHCI_PORTSC_PED\) == 0 \|\|\n\t    \(portsc & DRV_XHCI_PORTSC_PLS_MASK\) != 0\)\n\t\treturn DRV_XHCI_PORT_RESET_FAILED;\n//'
# M36: a link that wobbles while the reset still runs is not given the warm reset.
mutate M36 's/\tif \(\(portsc & DRV_XHCI_PORTSC_PR\) == 0 &&\n\t    \(portsc & DRV_XHCI_PORTSC_CCS\) == 0\)\n\t\treturn 0;/\tif ((portsc \& DRV_XHCI_PORTSC_CCS) == 0)\n\t\treturn 0;/'
# M37: a connection change after the reset is not given the warm reset.
mutate M37 's/\tif \(\(portsc & DRV_XHCI_PORTSC_PR\) == 0 &&\n\t    \(portsc & DRV_XHCI_PORTSC_CCS\) == 0\)\n\t\treturn 0;/\tif ((portsc \& DRV_XHCI_PORTSC_CSC) != 0)\n\t\treturn 0;/'
# M38: a warm reset that was given is given again.
mutate M38 's/return marked \? DRV_XHCI_WARM_NONE : DRV_XHCI_WARM_ISSUE;/return DRV_XHCI_WARM_ISSUE;/'
# M39: a cold attach port is left alone.
mutate M39 's/\t\t  \(portsc & DRV_XHCI_PORTSC_CAS\) != 0;/\t\t  0;/'
# M40: a port that resets is given another reset.
mutate M40 's/\tif \(\(portsc & DRV_XHCI_PORTSC_PR\) != 0 \|\|\n\t    \(portsc & DRV_XHCI_PORTSC_PP\) == 0\)\n\t\treturn DRV_XHCI_WARM_NONE;/\tif ((portsc \& DRV_XHCI_PORTSC_PP) == 0)\n\t\treturn DRV_XHCI_WARM_NONE;/'
# M41: a USB 2 port is given a warm reset by the worker.
mutate M41 's/\tif \(speed != 0U && speed < DRV_XHCI_PORTSC_SPEED_SUPER\)\n\t\treturn DRV_XHCI_WARM_NONE;\n//'
# M42: the mark is never cleared when the port comes back.
mutate M42 's/\t\treturn DRV_XHCI_WARM_CLEAR;/\t\treturn DRV_XHCI_WARM_NONE;/'
# M43: a Compliance link is left alone.
mutate M43 's/\t\t  link == DRV_XHCI_LINK_COMPLIANCE \|\|\n//'
# M44: a port without power is given a warm reset.
mutate M44 's/ \|\|\n\t    \(portsc & DRV_XHCI_PORTSC_PP\) == 0\)\n\t\treturn DRV_XHCI_WARM_NONE;/)\n\t\treturn DRV_XHCI_WARM_NONE;/'
# M45: an Inactive link is left alone by the worker.
mutate M45 's/\ttrouble = link == DRV_XHCI_LINK_INACTIVE \|\|\n/\ttrouble = 0 ||\n/'
# M46: a port that is not enabled counts as back.
mutate M46 's/\tif \(marked && \(portsc & DRV_XHCI_PORTSC_PED\) != 0 &&\n\t    drv_xhci_link_usable\(1U, link\)\)/\tif (marked \&\& drv_xhci_link_usable(1U, link))/'
# M47: a USB 2 resume is told late after its signal alone.
mutate M47 's/DRV_XHCI_RESUME_SLOW_HIGH_MS\t\\\n\t\(DRV_XHCI_RESUME_SIGNAL_MS \+ DRV_XHCI_RESUME_EXIT_MS\)/DRV_XHCI_RESUME_SLOW_HIGH_MS\t\\\n\t(DRV_XHCI_RESUME_SIGNAL_MS)/'
# M48: a USB 2 resume is judged like a USB 3 one.
mutate M48 's/\treturn elapsed_ms > DRV_XHCI_RESUME_SLOW_HIGH_MS;/\treturn elapsed_ms > DRV_XHCI_RESUME_SLOW_SUPER_MS;/'
# M49: the clock cut is not allowed for.
mutate M49 's/DRV_XHCI_TICK_MS\t1U/DRV_XHCI_TICK_MS\t0U/'
# M50: a USB 3 resume is told late at once.
mutate M50 's/DRV_XHCI_RESUME_SLOW_SUPER_MS\t20U/DRV_XHCI_RESUME_SLOW_SUPER_MS\t0U/'

echo "mutations: $n, survived or not applied: $survived"
[ "$survived" -eq 0 ]
