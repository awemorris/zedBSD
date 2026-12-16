#!/bin/sh
# Static check of where the x86_64 exception stacks (IST1 to IST4) live.
#
#   sh tests/amd64-ist-guard-static-check.sh [ROOT]
#
# The stacks come from the kernel stack window, where an unmapped guard lies
# below each of them, and they exist before the tables that name them are
# loaded, on the boot CPU and on every secondary CPU.  The host test covers
# the logic of descriptor.c; the order of the calls in cmain.c and smp.c is
# read here.  Prints `ok: ...` or `FAIL: ...` per check and `PASS` or `FAIL`
# last; exits 1 on any failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
X=$ROOT/src/hal/x86_64
fail=0

ok() { echo "ok: $1"; }
bad() { echo "FAIL: $1"; fail=1; }

# has FILE PATTERN WHAT: the fixed pattern is in the file.
has() {
	if grep -qF -- "$2" "$1"; then ok "$3"; else bad "$3"; fi
}

# hasnot FILE PATTERN WHAT: the extended pattern is not in the file.
hasnot() {
	if grep -qE -- "$2" "$1"; then bad "$3"; else ok "$3"; fi
}

# line FILE PATTERN: the line number of the first match of the fixed pattern, or 0.
line() {
	grep -nF -- "$2" "$1" | sed -n 1p | cut -d: -f1 | grep . || echo 0
}

# before FILE A B WHAT: A is found, and the first B comes after the first A.
before() {
	a=$(line "$1" "$2")
	b=$(line "$1" "$3")
	if [ "$a" -gt 0 ] && [ "$b" -gt "$a" ]; then ok "$4"; else bad "$4"; fi
}

# descriptor.c: no stack in the state, and every stack from the window.
hasnot "$X/descriptor.c" 'uint8_t [a-z_]*_stack\[' 'descriptor.c holds no stack array'
n=$(grep -cF 'amd64_stack_map(' "$X/descriptor.c")
if [ "$n" = 1 ]; then ok 'descriptor.c takes its stacks from the window in one place'; else bad 'descriptor.c takes its stacks from the window in one place'; fi
hasnot "$X/descriptor.c" 'amd64_stack_unmap' 'descriptor.c never gives a stack back'
for i in 1 2 3 4; do
	n=$(grep -cE "state->tss\.ist$i = ist_bottoms\[cpu\]\[$((i - 1))\] \+ AMD64_STACK_SIZE;" "$X/descriptor.c")
	if [ "$n" = 1 ]; then ok "the TSS names the top of IST$i"; else bad "the TSS names the top of IST$i"; fi
done
has "$X/descriptor.c" '_Static_assert(AMD64_STACK_GUARD_SIZE >= 8192U' 'the guard is deeper than the largest frame'
has "$X/descriptor.c" 'HAL_FATAL("amd64 exception stacks not prepared");' 'init stops when the stacks are not prepared'
before "$X/descriptor.c" 'HAL_FATAL("amd64 exception stacks not prepared");' 'hal_memset(state' 'init checks the stacks before it clears the state'

# The boot CPU: the stacks are made after the allocator is ready and before the tables load.
before "$X/cmain.c" 'prekern_amd64_range_page_init();' 'amd64_descriptor_prepare(' 'the boot CPU makes its stacks after the allocator is ready'
before "$X/cmain.c" 'amd64_descriptor_prepare(' 'amd64_descriptor_init();' 'the boot CPU makes its stacks before the tables load'

# A secondary CPU: its stacks are made before it is started.
before "$X/smp.c" 'amd64_descriptor_prepare(' 'amd64_lapic_send_init(' 'a secondary CPU gets its stacks before the INIT message'
has "$X/smp.c" 'amd64_descriptor_prepare(cpu->logical_id)' 'start_one makes the stacks of the CPU it starts'

if [ "$fail" = 0 ]; then echo PASS; else echo FAIL; fi
exit "$fail"
