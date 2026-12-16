#!/bin/sh
# Mutation check of tests/i386-nmi-host-test.c.
#
#   sh tests/i386-nmi-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/i386/nmi.c; the test
# must FAIL (or abort) for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived, did not apply
# or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/i386-nmi-mut}
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of nmi.c and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/src/hal/i386" "$WORK/$id/tests"
	cp "$ROOT/src/hal/i386/"*.h "$ROOT/src/hal/i386/nmi.c" "$WORK/$id/src/hal/i386/"
	cp "$ROOT/tests/i386-nmi-host-test.c" "$WORK/$id/tests/"
	ln -sfn "$ROOT/src/hal/x86" "$WORK/$id/src/hal/x86"
	perl -0pi -e "$expr" "$WORK/$id/src/hal/i386/nmi.c"
	if cmp -s "$ROOT/src/hal/i386/nmi.c" "$WORK/$id/src/hal/i386/nmi.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -g -Wall -Wextra -I"$WORK/$id/src" -I"$ROOT/include" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/tests/i386-nmi-host-test.c" -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# M1: a chipset error is only noted.
mutate M1 's/action == X86_NMI_ACTION_FATAL/0/'
# M2: the latch is not acknowledged.
mutate M2 's/\ti386_bsp_nmi_reason_clear\(reason\);\n//'
# M3: the NMI is taken as a stop request.
mutate M3 's/x86_nmi_action\(0, reason\)/x86_nmi_action(1, reason)/'
# M4: a CPU number out of range is noted.
mutate M4 's/\tif \(cpu >= I386_NMI_CPU_MAX\)\n\t\treturn;\n//'
# M5: the NMI path enables interrupts.
mutate M5 's/(\trecord\.cpu = \(uint32_t\)cpu;)/\thal_irq_enable();\n$1/'
# M6: the report does not put the interrupt state back.
mutate M6 's/\tif \(enabled\)\n\t\thal_irq_enable\(\);\n\}/}/'
# M7: every report is printed.
mutate M7 's/\t\twanted = x86_nmi_report_wanted\(number\);/\t\twanted = 1;/'
# M8: the NMI path prints the note itself.
mutate M8 's/(\tx86_nmi_note\(&nmi_slots\[cpu\], &record\);)/$1\n\ti386_nmi_report();/'
# M9: the ring is not reported.
mutate M9 's/\(uint32_t\)\(record\.cs & 3U\)/0U/'
# M10: the place is reported wrongly.
mutate M10 's/\(uint32_t\)record\.rip,/0U,/'
# M11: the slots are shared by every CPU.
mutate M11 's/&nmi_slots\[cpu\]\)/\&nmi_slots[0])/g; s/&nmi_slots\[cpu\],/&nmi_slots[0],/g'
# M12: a report never drops the mark, so every interrupt asks the CPU.
mutate M12 's/\t__atomic_store_n\(&nmi_noted, 0, __ATOMIC_SEQ_CST\);\n//'
# M13: a report drops the mark although another CPU has a note.
mutate M13 's/\tif \(nmi_any_waiting\(\)\)\n\t\t__atomic_store_n\(&nmi_noted, 1, __ATOMIC_SEQ_CST\);\n//'
# M14: the NMI path does not raise the mark.
mutate M14 's/\t__atomic_store_n\(&nmi_noted, 1, __ATOMIC_SEQ_CST\);\n\}/}/'
# M15: the report does not look at the mark first.
mutate M15 's/\tif \(!__atomic_load_n\(&nmi_noted, __ATOMIC_SEQ_CST\)\)\n\t\treturn;\n//'
# M16: a chipset error stops without giving up the atomic guard.
mutate M16 's/\t\ti386_atomic_guard_abandon\(\);\n\n//'
# M17: the atomic guard is given up after the console waits are bounded.
mutate M17 's/(\t\ti386_atomic_guard_abandon\(\);\n)(\n\t\t\/\* Bounds[^\n]*\n\t\ti386_bsp_cons_fatal\(\);\n)/$2$1/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
