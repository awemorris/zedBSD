#!/bin/sh
# Mutation check of tests/amd64-int-class-host-test.c.
#
#   sh tests/amd64-int-class-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/int-class.c;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply or did not build.  The directories under WORKDIR are reused, never
# removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-int-class-mut}
SRC=src/hal/x86_64/int-class.c
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the source and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/src/hal/x86_64" "$WORK/$id/tests"
	for f in int-class.h defs.h irq.h bsp-pcat/acpi.h; do
		mkdir -p "$WORK/$id/src/hal/x86_64/$(dirname "$f")"
		cp "$ROOT/src/hal/x86_64/$f" "$WORK/$id/src/hal/x86_64/$f"
	done
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	cp "$ROOT/tests/amd64-int-class-host-test.c" "$WORK/$id/tests/amd64-int-class-host-test.c"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -I"$ROOT/include" \
	    "$WORK/$id/tests/amd64-int-class-host-test.c" -o "$WORK/$id/test" \
	    >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: vector 2 is a fault, like the other exceptions.
mutate M1 's/if \(vector == AMD64_INT_VECTOR_NMI\)\n\t\treturn AMD64_INT_CLASS_NMI;\n//'
# M2: the NMI runs the user-return work from ring 3.
mutate M2 's/if \(class == AMD64_INT_CLASS_IRQ\)\n\t\treturn 1;/if (class == AMD64_INT_CLASS_IRQ || class == AMD64_INT_CLASS_NMI)\n\t\treturn 1;/'
# M3: the last IRQ vector is off by one.
mutate M3 's/vector <= INT_IRQ_BASE \+ IRQ_MAX/vector < INT_IRQ_BASE + IRQ_MAX/'
# M4: the MSI range ends one vector late.
mutate M4 's/vector < AMD64_VECTOR_MSI_BASE \+ AMD64_VECTOR_MSI_COUNT/vector <= AMD64_VECTOR_MSI_BASE + AMD64_VECTOR_MSI_COUNT/'
# M5: a system-call vector from ring 0 is a system call.
mutate M5 's/ && user\)/)/'
# M6: the exception range ends one vector late.
mutate M6 's/vector < AMD64_INT_EXCEPTION_COUNT/vector <= AMD64_INT_EXCEPTION_COUNT/'
# M7: the first IRQ vector is off by one.
mutate M7 's/vector >= INT_IRQ_BASE &&/vector > INT_IRQ_BASE \&\&/'
# M8: the first MSI vector is off by one.
mutate M8 's/vector >= AMD64_VECTOR_MSI_BASE &&/vector > AMD64_VECTOR_MSI_BASE \&\&/'
# M9: the notify vector is taken for the TLB one.
mutate M9 's/vector == AMD64_VECTOR_NOTIFY\)\n\t\treturn AMD64_INT_CLASS_NOTIFY/vector == AMD64_VECTOR_NOTIFY)\n\t\treturn AMD64_INT_CLASS_TLB/'
# M10: the spurious vector is not recognised.
mutate M10 's/if \(vector == AMD64_VECTOR_SPURIOUS\)\n\t\treturn AMD64_INT_CLASS_SPURIOUS;\n//'
# M11: the kernel's interrupts run the user-return work.
mutate M11 's/\tif \(\(cs & SELECTOR_PRIVILEGE_MASK\) != SELECTOR_RING_USER\)\n\t\treturn 0;\n//'
# M12: an exception returns to user like an asynchronous interrupt.
mutate M12 's/if \(class == AMD64_INT_CLASS_SPURIOUS\)\n\t\treturn 1;/if (class == AMD64_INT_CLASS_SPURIOUS || class == AMD64_INT_CLASS_FAULT)\n\t\treturn 1;/'
# M13: only bit 0 of the privilege level decides user mode.
mutate M13 's/user = \(cs & SELECTOR_PRIVILEGE_MASK\) == SELECTOR_RING_USER;/user = (cs \& 1U) == 1U;/'
# M14: a negative vector is an exception.
mutate M14 's/vector >= 0 &&/vector >= -1 \&\&/'
# M15: the error vector is not recognised.
mutate M15 's/if \(vector == AMD64_VECTOR_ERROR\)\n\t\treturn AMD64_INT_CLASS_ERROR;\n//'
# M16: vector 18 is a fault, like the other exceptions.
mutate M16 's/if \(vector == AMD64_INT_VECTOR_MCE\)\n\t\treturn AMD64_INT_CLASS_MCE;\n//'
# M17: the machine check runs the user-return work from ring 3.
mutate M17 's/if \(class == AMD64_INT_CLASS_IRQ\)\n\t\treturn 1;/if (class == AMD64_INT_CLASS_IRQ || class == AMD64_INT_CLASS_MCE)\n\t\treturn 1;/'
# M18: an entry from ring 0 swaps GS too.
mutate M18 's/return \(cs & SELECTOR_PRIVILEGE_MASK\) == SELECTOR_RING_USER;/return 1;/'
# M19: only bit 0 of the privilege level decides the swap.
mutate M19 's/return \(cs & SELECTOR_PRIVILEGE_MASK\) == SELECTOR_RING_USER;/return (cs \& 1U) == 1U;/'
# M20: an entry from ring 3 does not swap GS.
mutate M20 's/return \(cs & SELECTOR_PRIVILEGE_MASK\) == SELECTOR_RING_USER;/return 0;/'
# M21: every GS base is the user's.
mutate M21 's/return \(int64_t\)gs_base < 0;/return 0;/'
# M22: a zero GS base is taken for the kernel's.
mutate M22 's/return \(int64_t\)gs_base < 0;/return (int64_t)gs_base <= 0;/'
# M23: the sign is read the wrong way round.
mutate M23 's/return \(int64_t\)gs_base < 0;/return (int64_t)gs_base > 0;/'
# M24: only the top of the address space counts as the kernel's.
mutate M24 's/return \(int64_t\)gs_base < 0;/return gs_base >= AMD64_IMAGE_BASE + 0x100000000ULL;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
