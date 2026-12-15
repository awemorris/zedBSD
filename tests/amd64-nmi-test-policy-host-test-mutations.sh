#!/bin/sh
# Mutation check of tests/amd64-nmi-test-policy-host-test.c.
#
#   sh tests/amd64-nmi-test-policy-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/hal/x86_64/bsp-pcat/nmi-test-policy.c;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not
# apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/amd64-nmi-test-policy-mut}
SRC=src/hal/x86_64/bsp-pcat/nmi-test-policy.c
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the source and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	rm -rf "${WORK:?}/$id"
	mkdir -p "$WORK/$id/src/hal/x86_64/bsp-pcat" "$WORK/$id/tests"
	cp "$ROOT/src/hal/x86_64/bsp-pcat/nmi-test-policy.h" "$WORK/$id/src/hal/x86_64/bsp-pcat/nmi-test-policy.h"
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	cp "$ROOT/tests/amd64-nmi-test-policy-host-test.c" "$WORK/$id/tests/amd64-nmi-test-policy-host-test.c"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT/include" \
	    "$WORK/$id/tests/amd64-nmi-test-policy-host-test.c" -o "$WORK/$id/test" \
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

# M1: the name is not compared to the end (a lookalike token matches).
mutate M1 's/index < name_length; index\+\+/index < name_length - 1U; index++/'
# M2: a tab does not separate tokens.
mutate M2 's/c == .\\t. \|\| //'
# M3: zero rounds are accepted.
mutate M3 's/ok && parsed_rounds >= 1U &&/ok \&\&/'
# M4: the seconds limit is off by one.
mutate M4 's/if \(number > limit\)/if (number >= limit)/'
# M5: a token with trailing junk is accepted.
mutate M5 's/\(text\[position\] == .\\0. \|\| is_separator\(text\[position\]\)\)\) \{/1) {/'
# M6: the comma is not required.
mutate M6 's/if \(ok && position < capacity && text\[position\] == .,.\) \{/if (ok) {/'
# M7: a round is due one counter step early.
mutate M7 's/if \(elapsed < target\)/if (elapsed + 1U < target)/'
# M8: the round spacing is ignored (every round is due with round 0).
mutate M8 's/\(uint64_t\)seconds \+ \(uint64_t\)fired/(uint64_t)seconds/'
# M9: rounds past the last are still due.
mutate M9 's/if \(fired >= rounds\)\n\t\treturn 0;/if (fired > rounds)\n\t\treturn 0;/'
# M10: a zero frequency is not refused.
mutate M10 's/if \(frequency == 0U\)\n\t\treturn 0;//'
# M11: odd rounds also come from CPU 0.
mutate M11 's/return cpu != 0U;/return 1;/'
# M12: even rounds come from any CPU.
mutate M12 's/if \(\(fired & 1U\) == 0U\)\n\t\treturn cpu == 0U;/if ((fired \& 1U) == 0U)\n\t\treturn 1;/'
# M13: a single CPU system never sends.
mutate M13 's/if \(cpu_count <= 1U\)\n\t\treturn cpu == 0U;/if (cpu_count <= 1U)\n\t\treturn 0;/'
# M14: the capacity is not honoured when comparing the name.
mutate M14 's/position \+ index >= capacity \|\| //'
# M15: a number needs no digit.
mutate M15 's/if \(digits == 0\)\n\t\treturn 0;//'

# M16: the summary does not wait for the settle time.
mutate M16 's/ - 1U \+ AMD64_NMI_TEST_SETTLE_SECONDS\)/ - 1U)/'
# M17: the summary is due before every round was sent.
mutate M17 's/if \(fired < rounds\)\n\t\treturn 0;//'
# M18: a zero frequency is not refused by the summary.
mutate M18 's/\/\* A counter without a rate cannot time the wait\. \*\/\n\tif \(frequency == 0U\)\n\t\treturn 0;//'
# M19: a CPU is expected to receive the rounds it sent itself.
mutate M19 's/return sent_total - sent_by_cpu;/return sent_total;/'
# M20: a single CPU expects nothing.
mutate M20 's/if \(cpu_count <= 1U\)\n\t\treturn sent_total;/if (cpu_count <= 1U)\n\t\treturn 0U;/'
# M21: the ring is read from the wrong bits.
mutate M21 's/\(cs & 3U\) == 3U/(cs \& 1U) == 1U/'
# M22: a failed send is ignored.
mutate M22 's/if \(errors != 0U\)/if (errors == 0xffffffffU)/'
# M23: sent counts that do not add up to the rounds are ignored.
mutate M23 's/if \(sent_total != \(uint64_t\)rounds\)/if (0)/'
# M24: more NMIs than were sent pass.
mutate M24 's/if \(extra\)\n\t\treturn AMD64_NMI_TEST_EXTRA;//'
# M25: a missing NMI passes.
mutate M25 's/if \(lost\)\n\t\treturn AMD64_NMI_TEST_LOST;//'
# M26: a run that never hit ring 3 passes.
mutate M26 's/if \(ring3_total == 0U\)\n\t\treturn AMD64_NMI_TEST_NO_RING3;//'
# M27: extra is decided before lost.
mutate M27 's/(\t\/\* A missing NMI is the worst[^\n]*\n\tif \(lost\)\n\t\treturn AMD64_NMI_TEST_LOST;\n)\n(\t\/\* More NMIs than were sent[^\n]*\n\tif \(extra\)\n\t\treturn AMD64_NMI_TEST_EXTRA;\n)/$2\n$1/'
# M28: two result names are swapped.
mutate M28 's/return "LOST";/return "EXTRA";/; s/return "EXTRA";\n\tcase AMD64_NMI_TEST_NO_RING3/return "LOST";\n\tcase AMD64_NMI_TEST_NO_RING3/'

# M29: an unreadable counter is given up on at once (the hook does not retry).
mutate M29 's/if \(waited_ms >= AMD64_NMI_TEST_WAIT_MS\)\n\t\treturn AMD64_NMI_TEST_WAIT_GIVE_UP;\n\n\t\/\* Tries again at a later tick\. \*\/\n\treturn AMD64_NMI_TEST_WAIT_KEEP;/return AMD64_NMI_TEST_WAIT_GIVE_UP;/'
# M30: the wait has no limit (the hook never gives up).
mutate M30 's/if \(waited_ms >= AMD64_NMI_TEST_WAIT_MS\)/if (0)/'
# M31: the limit is off by one.
mutate M31 's/waited_ms >= AMD64_NMI_TEST_WAIT_MS/waited_ms > AMD64_NMI_TEST_WAIT_MS/'
# M32: a readable counter is not armed from.
mutate M32 's/if \(counter_ok\)\n\t\treturn AMD64_NMI_TEST_WAIT_ARM;//'
# M33: no parameter does not stop the hook.
mutate M33 's/if \(!parsed\)\n\t\treturn AMD64_NMI_TEST_WAIT_NONE;//'
# M34: a tick counts as a fixed millisecond whatever its rate.
mutate M34 's/return 1000U \/ tick_hz;/return 1U;/'
# M35: a zero rate counts nothing.
mutate M35 's/if \(tick_hz == 0U\)\n\t\treturn 1000U;/if (tick_hz == 0U)\n\t\treturn 0U;/'

# M36: the offset is always 0.
mutate M36 's/return AMD64_NMI_TEST_OFFSET_MIN_US \+ \(uint32_t\)spread;/return 0U;/'
# M37: the offset is always the shortest one (the rounds do not vary).
mutate M37 's/return AMD64_NMI_TEST_OFFSET_MIN_US \+ \(uint32_t\)spread;/return AMD64_NMI_TEST_OFFSET_MIN_US;/'
# M38: the span is one too wide.
mutate M38 's/% AMD64_NMI_TEST_OFFSET_SPAN_US;/% (AMD64_NMI_TEST_OFFSET_SPAN_US + 1U);/'
# M39: the step is 0 (every round waits the same).
mutate M39 's/\* AMD64_NMI_TEST_OFFSET_STEP_US\)/* 0U)/'
# M40: the wait is not over at exactly the offset.
mutate M40 's/if \(elapsed < needed\)/if (elapsed <= needed)/'
# M41: the counter's rate is ignored.
mutate M41 's/needed = whole \+ part;/needed = offset_us;/'
# M42: a counter without a rate is waited for.
mutate M42 's/if \(frequency == 0U\)\n\t\treturn 1;\n\n\t\/\* Takes the time passed/if (frequency == 0U)\n\t\treturn 0;\n\n\t\/* Takes the time passed/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
