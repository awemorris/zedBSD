#!/bin/sh
# Static check of the machine-check wiring of the x86 HALs.
#
#   sh tests/x86-mce-static-check.sh [ROOT]
#
# The host tests cover the pure policy; the promises below live in the
# interrupt path and the CPU start-up order, which no host test runs.  This
# checks them by reading the sources.  Prints `ok: ...` or `FAIL: ...` per
# check and `PASS` or `FAIL` last; exits 1 on any failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
X=$ROOT/src/hal/x86_64
I=$ROOT/src/hal/i386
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

# line FILE PATTERN [N]: the line number of the Nth (default 1st) match of the fixed pattern, or 0.
line() {
	grep -nF -- "$2" "$1" | sed -n "${3:-1}p" | cut -d: -f1 | grep . || echo 0
}

# before FILE A B WHAT: A is found, and the first B comes after the first A.
before() {
	a=$(line "$1" "$2")
	b=$(line "$1" "$3")
	if [ "$a" -gt 0 ] && [ "$b" -gt "$a" ]; then ok "$4"; else bad "$4"; fi
}

# x86_64: the machine-check gate runs on its own stack.
has "$X/int.c" 'idt[18].ist = 3;' 'x86_64: vector 18 uses IST3'
has "$X/descriptor.c" 'state->tss.ist3 = ist_bottoms[cpu][2] + AMD64_STACK_SIZE;' 'x86_64: the TSS names the machine-check stack'

# x86_64: the machine check never writes a machine-check register.
hasnot "$X/mce.c" 'wrmsr|asm_write_msr' 'x86_64: mce.c does not write an MSR'
hasnot "$I/mce.c" 'wrmsr' 'i386: mce.c does not write an MSR'

# x86_64: int_handler hands the machine check over before the user frame is registered.
start=$(line "$X/int.c" 'int_handler(')
mce=$(line "$X/int.c" 'if (class == AMD64_INT_CLASS_MCE) {')
frame=$(line "$X/int.c" 'amd64_task_enter_user_frame(frame);')
if [ "$start" -gt 0 ] && [ "$mce" -gt "$start" ] && [ "$frame" -gt "$mce" ]; then
	ok 'x86_64: the machine-check branch is before the user frame is registered'
else
	bad 'x86_64: the machine-check branch is before the user frame is registered'
fi
has "$X/int.c" 'amd64_mce_handle(frame);' 'x86_64: the branch calls the machine-check handler'
has "$X/int.c" 'HAL_FATAL("amd64 machine check reached the fault path");' 'x86_64: the fault path refuses vector 18'

# x86_64: CR4.MCE is added only after the interrupt table is loaded, on every CPU.
before "$X/cmain.c" 'prekern_amd64_int_init();' 'amd64_cpu_enable_mce();' 'x86_64: the boot CPU enables MCE after its interrupt table'
before "$X/smp.c" 'amd64_int_load();' 'amd64_cpu_enable_mce();' 'x86_64: an application CPU enables MCE after its interrupt table'
n=$(grep -cF 'amd64_cr4_with_mce(' "$X/asm.c")
if [ "$n" = 1 ]; then ok 'x86_64: asm.c adds MCE in one place only'; else bad 'x86_64: asm.c adds MCE in one place only'; fi
owner=$(awk '/^[a-z_0-9]+\($/ { name = $0 } /amd64_cr4_with_mce\(/ { print name; exit }' "$X/asm.c")
if [ "$owner" = 'amd64_cpu_enable_mce(' ]; then
	ok 'x86_64: the MCE bit is added by amd64_cpu_enable_mce, not by amd64_cpu_init'
else
	bad 'x86_64: the MCE bit is added by amd64_cpu_enable_mce, not by amd64_cpu_init'
fi
has "$X/asm.c" 'amd64_cr4_with_mce(cr4, amd64_mce_available())' 'x86_64: the bit is added only for a CPU that has the exception'

# i386: int_handler hands the machine check over before the user frame is registered.
start=$(line "$I/int.c" 'int_handler(')
mce=$(line "$I/int.c" 'if (int_num == INT_MACHINE_CHECK) {')
frame=$(line "$I/int.c" 'i386_task_enter_user_frame(fp);')
if [ "$start" -gt 0 ] && [ "$mce" -gt "$start" ] && [ "$frame" -gt "$mce" ]; then
	ok 'i386: the machine-check branch is before the user frame is registered'
else
	bad 'i386: the machine-check branch is before the user frame is registered'
fi
has "$I/int.c" 'i386_mce_handle(fp);' 'i386: the branch calls the machine-check handler'

# i386: CR4.MCE is set after the interrupt table is loaded, on every CPU, and only with MCE and MCA.
before "$I/cmain.c" 'i386_int_init();' 'i386_mce_init_cpu();' 'i386: the boot CPU enables MCE after its interrupt table'
before "$I/smp.c" 'i386_int_load();' 'i386_mce_init_cpu();' 'i386: an application CPU enables MCE after its interrupt table'
has "$I/mce.c" '!x86_mce_cpuid_has_mce(edx) || !x86_mce_cpuid_has_mca(edx)' 'i386: MCE needs both CPUID bits'

# The build lists the new files.
has "$ROOT/mk/platform-x86_64/vmunix.mk" 'src/hal/x86_64/mce.c' 'mk: x86_64 builds mce.c'
for p in i386 pc9821 pc9801ns; do
	has "$ROOT/mk/platform-$p/vmunix.mk" 'src/hal/i386/mce.c' "mk: $p builds i386 mce.c"
done
for p in x86_64 i386 pc9821 pc9801ns; do
	has "$ROOT/mk/platform-$p/vmunix.mk" 'src/hal/x86/mce-policy.c' "mk: $p builds mce-policy.c"
done

if [ "$fail" = 0 ]; then echo PASS; else echo FAIL; fi
exit "$fail"
