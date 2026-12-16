#!/bin/sh
# Host test of the i386 atomic-operation guard.
#
#   sh tests/i386-atomic-guard-host-test.sh [WORKDIR]
#   sh tests/i386-atomic-guard-host-test.sh --mutations [WORKDIR]
#
# Builds tests/i386-atomic-guard-host-test.c (a 32-bit program that includes
# src/hal/i386/atomic.c) and runs the cases T1..T9 one process each under
# timeout, then checks the source for the guard's shape and its call sites
# (S1).  The last line is "i386-atomic-guard: PASS" or
# "i386-atomic-guard: FAIL (n)"; the exit status is 1 on any failure.
#
# --mutations runs the mutation check: each mutation changes one thing in a
# copy of the source, and the cases (M1..M11) or the static checks (SM1..SM4)
# must FAIL for it.  Prints "Mn: KILLED" or "Mn: SURVIVED"; the last line
# counts them; exit status 1 if one survived, did not apply or did not build.
#
# Nothing is deleted: every build goes to a fresh or overwritten file under
# WORKDIR (default build/tmp/i386-atomic-guard, or $TMPDIR when set).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
MUT=0
if [ "${1:-}" = "--mutations" ]; then
	MUT=1
	shift
fi
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/i386-atomic-guard}
CASE_TIMEOUT=${CASE_TIMEOUT:-20}
LONG_TIMEOUT=${LONG_TIMEOUT:-90}
mkdir -p "$WORK"
CASES="T1 T2 T3 T4 T5 T6 T7 T8 T9"

# build_test TREE OUT: compiles the test against the atomic.c of that tree (TREE/src/hal/i386, TREE/tests).
build_test() {
	cc -m32 -march=i686 -std=gnu11 -O1 -g -Wall -Wextra -pthread -fno-pic -no-pie \
	    -DHAL_ARCH_I386 -DI386_ATOMIC_GUARD_TEST -I"$1/src" -I"$ROOT/include" \
	    "$1/tests/i386-atomic-guard-host-test.c" -o "$2" >"$2.build.log" 2>&1
}

# run_cases BIN LOG: runs each case under timeout; returns the number of cases that failed.
run_cases() {
	bad=0
	: >"$2"
	for c in $CASES; do
		limit=$CASE_TIMEOUT
		case "$c" in
		T8|T9) limit=$LONG_TIMEOUT ;;
		esac
		if timeout "$limit" "$1" "$c" >>"$2" 2>&1; then
			:
		else
			rc=$?
			if [ "$rc" = 124 ]; then
				echo "FAIL $c: timeout" >>"$2"
			else
				echo "FAIL $c: exit $rc" >>"$2"
			fi
			bad=$((bad + 1))
		fi
	done
	return $bad
}

# static_checks R: the guard's shape and its call sites in the tree R (S1); returns the number of failed checks.
static_checks() {
	R=$1
	H=$R/src/hal/i386
	fails=0
	fail() {
		echo "FAIL S1-$1: $2"
		fails=$((fails + 1))
	}

	# 1: the xchg loop is gone.
	if grep -q 'hal_atomic_uint_try_acquire(' "$H/atomic.c"; then
		fail 1 "atomic.c still takes the guard with hal_atomic_uint_try_acquire"
	fi

	# 2: the two LOCK CMPXCHG are inside the block that a uniprocessor build leaves out.
	if ! awk '
	    /^#[ \t]*if/ {
		depth++
		kind[depth] = "other"
		ok[depth] = ok[depth - 1]
		if ($0 ~ /^#[ \t]*if[ \t]+!defined\(HAL_CPU_UP\)/) { kind[depth] = "nonup"; ok[depth] = 1 }
		else if ($0 ~ /^#[ \t]*if[ \t]+defined\(HAL_CPU_UP\)/) { kind[depth] = "up"; ok[depth] = 0 }
		next
	    }
	    /^#[ \t]*else/ {
		if (kind[depth] == "nonup") ok[depth] = 0
		else if (kind[depth] == "up") ok[depth] = 1
		next
	    }
	    /^#[ \t]*endif/ { depth--; next }
	    /lock cmpxchgl/ { total++; if (!ok[depth]) outside++ }
	    END { exit !(total == 2 && outside == 0) }
	' "$H/atomic.c"; then
		fail 2 "atomic.c must have exactly two lock cmpxchgl, both where a uniprocessor build leaves them out"
	fi

	# 3: hal_atomic_enter looks at i386_smp_started before it takes the guard.
	if ! awk '/^hal_atomic_enter\(/ { on = 1 }
	    on && /if \(!i386_smp_started\)/ { seen = 1 }
	    on && /atomic_guard_enter\(/ { ok = seen; exit }
	    END { exit !ok }' "$H/atomic.c"; then
		fail 3 "hal_atomic_enter takes the guard before it looks at i386_smp_started"
	fi

	# 4: abandon looks at i386_smp_started before it runs the instruction.
	if ! awk '/^i386_atomic_guard_abandon\(/ { on = 1 }
	    on && /if \(!i386_smp_started\)/ { seen = 1 }
	    on && /atomic_guard_release\(/ { ok = seen; exit }
	    END { exit !ok }' "$H/atomic.c"; then
		fail 4 "i386_atomic_guard_abandon runs the release before it looks at i386_smp_started"
	fi

	# 5: the supervisor fault path gives the guard up before the kernel's fault entry.
	if ! awk '/^handle_fault\(/ { on = 1 }
	    on && /HAL_FATAL\("user fault handler returned"\);/ { fatal = 1 }
	    on && /^[ \t]+i386_atomic_guard_abandon\(\);/ { count++; if (fatal && !handler) ok = 1 }
	    on && /handled = kernel_sys_fault_handler\(/ { handler = 1 }
	    END { exit !(ok && count == 1) }' "$H/int.c" \
	    || [ "$(grep -c '^[[:space:]]*i386_atomic_guard_abandon();' "$H/int.c")" != 1 ]; then
		fail 5 "int.c must give the guard up once, in the supervisor branch before kernel_sys_fault_handler"
	fi

	# 6: a chipset-error NMI gives the guard up before the console waits are bounded; a noted one does not.
	if ! awk '/if \(action == X86_NMI_ACTION_FATAL\) \{/ { on = 1 }
	    on && /^[ \t]+i386_atomic_guard_abandon\(\);/ { count++; if (!cons) ok = 1 }
	    on && /i386_bsp_cons_fatal\(\);/ { cons = 1 }
	    END { exit !(ok && count == 1) }' "$H/nmi.c" \
	    || [ "$(grep -c '^[[:space:]]*i386_atomic_guard_abandon();' "$H/nmi.c")" != 1 ]; then
		fail 6 "nmi.c must give the guard up once, in the fatal branch before i386_bsp_cons_fatal"
	fi

	# 7: the machine check gives the guard up before the console waits are bounded.
	if ! awk '/^i386_mce_handle\(/ { on = 1 }
	    on && /^[ \t]+i386_atomic_guard_abandon\(\);/ { count++; if (!cons) ok = 1 }
	    on && /i386_bsp_cons_fatal\(\);/ { cons = 1 }
	    END { exit !(ok && count == 1) }' "$H/mce.c" \
	    || [ "$(grep -c '^[[:space:]]*i386_atomic_guard_abandon();' "$H/mce.c")" != 1 ]; then
		fail 7 "mce.c must give the guard up once, before i386_bsp_cons_fatal"
	fi

	# 8: the fatal stop gives the guard up right after it disables interrupts, before it takes the fatal guard.
	if ! awk '/^fatal_stop\(/ { on = 1 }
	    on && /hal_fatal_guard_enter\(/ { exit !ok }
	    on && after && !/^[ \t]*$/ && !/^[ \t]*\/\*/ && !/^[ \t]*\*/ {
		ok = ($0 ~ /i386_atomic_guard_abandon\(\);/)
		after = 0
	    }
	    on && /\(void\)hal_irq_disable\(\);/ { after = 1 }
	    END { exit !ok }' "$H/lib.c"; then
		fail 8 "fatal_stop must give the guard up right after hal_irq_disable, before hal_fatal_guard_enter"
	fi

	# 9: the two stopping paths give the guard up before the console lock and the halt.
	for fn in hal_cpu_park hal_cpu_panic_all; do
		if ! awk -v fn="$fn" '$0 ~ "^" fn "\\(" { on = 1 }
		    on && /\(void\)hal_irq_disable\(\);/ { irq = 1 }
		    on && /^[ \t]+i386_atomic_guard_abandon\(\);/ { if (irq && !cons && !halt) ok = 1 }
		    on && /i386_bsp_cons_abandon\(\);/ { cons = 1 }
		    on && /asm_hlt\(\);/ { halt = 1; exit !ok }
		    END { exit !ok }' "$H/smp.c"; then
			fail 9 "$fn must give the guard up after hal_irq_disable and before i386_bsp_cons_abandon and asm_hlt"
		fi
	done
	if [ "$(grep -c '^[[:space:]]*i386_atomic_guard_abandon();' "$H/smp.c")" != 2 ]; then
		fail 9 "smp.c must give the guard up in exactly two places"
	fi

	# 10: nothing of the first design is left.
	if grep -rq -e 'i386_atomic_guard_fixup' -e 'atomic-guard\.S' "$R/src" "$R/mk" 2>/dev/null; then
		fail 10 "src or mk still names i386_atomic_guard_fixup or atomic-guard.S"
	fi

	# 11: a uniprocessor build has an empty inline abandon.
	if ! grep -q '^#if defined(HAL_CPU_UP)' "$H/atomic-guard.h" \
	    || ! grep -q '^static inline void' "$H/atomic-guard.h"; then
		fail 11 "atomic-guard.h has no empty inline abandon for a uniprocessor build"
	fi

	# 12: the console lock's comment no longer says that a report waits for itself.
	if grep -q 'would wait for itself' "$H/cons-lock.h"; then
		fail 12 "cons-lock.h still says a report would wait for itself"
	fi
	return $fails
}

if [ "$MUT" = 0 ]; then
	mkdir -p "$WORK/main/src" "$WORK/main/tests"
	ln -sfn "$ROOT/src/hal" "$WORK/main/src/hal"
	cp "$ROOT/tests/i386-atomic-guard-host-test.c" "$WORK/main/tests/"
	if ! build_test "$WORK/main" "$WORK/test"; then
		cat "$WORK/test.build.log"
		echo "i386-atomic-guard: FAIL (did not build)"
		exit 1
	fi
	run_cases "$WORK/test" "$WORK/run.log"
	nfail=$?
	cat "$WORK/run.log"
	static_checks "$ROOT"
	nfail=$((nfail + $?))
	if [ "$nfail" = 0 ]; then
		echo "i386-atomic-guard: PASS"
		exit 0
	fi
	echo "i386-atomic-guard: FAIL ($nfail)"
	exit 1
fi

# ---- mutations --------------------------------------------------------
HAL=src/hal/i386
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of atomic.c and runs the cases.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/$HAL" "$WORK/$id/tests"
	cp "$ROOT/$HAL/"*.h "$ROOT/$HAL/atomic.c" "$WORK/$id/$HAL/"
	cp "$ROOT/tests/i386-atomic-guard-host-test.c" "$WORK/$id/tests/"
	perl -0pi -e "$expr" "$WORK/$id/$HAL/atomic.c"
	if cmp -s "$ROOT/$HAL/atomic.c" "$WORK/$id/$HAL/atomic.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! build_test "$WORK/$id" "$WORK/$id/test"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if run_cases "$WORK/$id/test" "$WORK/$id/run.log"; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") failures: $(grep -o '^FAIL T[0-9]' "$WORK/$id/run.log" | sort -u | tr '\n' ' '))"
	fi
}

# mutate_static ID FILE PERL-EXPRESSION: applies the expression to a copy of FILE and runs the static checks on the copy.
mutate_static() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	mkdir -p "$WORK/$id/$HAL"
	cp "$ROOT/$HAL/"*.h "$ROOT/$HAL/"*.c "$WORK/$id/$HAL/"
	perl -0pi -e "$expr" "$WORK/$id/$HAL/$file"
	if cmp -s "$ROOT/$HAL/$file" "$WORK/$id/$HAL/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if static_checks "$WORK/$id" >"$WORK/$id/static.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/static.log") failures)"
	fi
}

# M1: an entry inside the CPU's own region waits for itself (T2, T8, T9).
mutate M1 's/\t\tif \(found == token\)\n\t\t\treturn 1U;\n//'
# M2: the guard word holds a constant, not the token (T1, T2).
mutate M2 's/: "r"\(token\)/: "r"(1U)/'
# M3: a nested entry reports that it took the guard (T2, T6).
mutate M3 's/\t\t\treturn 1U;/\t\t\treturn 0U;/'
# M4: a release by another CPU clears the word (T4).
mutate M4 's/__asm__ volatile\("lock cmpxchgl %2, %1"\n\t    : "\+a"\(found\), "\+m"\(atomic_guard\)\n\t    : "r"\(0U\)\n\t    : "memory", "cc"\);/found = atomic_guard;\n\tatomic_guard = 0U;/'
# M5: a leave by a CPU that did not hold the guard goes on (T7).
mutate M5 's/\tif \(found != token\)\n\t\t__builtin_trap\(\);\n//'
# M6: abandon runs the 486 instruction before a second CPU starts (T5).
mutate M6 's/\tif \(!i386_smp_started\)\n\t\treturn;\n//'
# M7: abandon releases nothing (T5).
mutate M7 's/\tfound = atomic_guard_release\(token\);\n\tUNUSED_PARAMETER\(found\);/\tfound = 0U;\n\tUNUSED_PARAMETER(found);/'
# M8: a nested entry takes the guard's bit (T6).
mutate M8 's/\tif \(nested != 0U\)\n\t\treturn cookie;\n//'
# M9: a leave releases the guard whether or not its region took it (T6).
mutate M9 's/if \(\(cookie & ATOMIC_COOKIE_GUARD\) != 0U\) \{\n\t\ttoken = atomic_cpu_token\(\);/if (1) {\n\t\ttoken = atomic_cpu_token();/'
# M10: a CPU that finds the guard held does not wait for it (T3, T8).
mutate M10 's/\t\tdo \{\n\t\t\thal_atomic_relax\(\);\n\t\t\} while \(atomic_guard != 0U\);/\t\treturn 0U;/'
# M11: abandon clears the word whoever holds it (T5).
mutate M11 's/(Leaves the guard alone[^\n]*\n\ttoken = atomic_cpu_token\(\);\n)\tfound = atomic_guard_release\(token\);/$1\tfound = 0U;\n\tatomic_guard = 0U;/'

# SM1: the fatal stop gives the guard up after it takes the fatal guard.
mutate_static SM1 lib.c 's/\t\/\* Gives up the atomic guard[^\n]*\n\ti386_atomic_guard_abandon\(\);\n\n//; s/(\tentry = hal_fatal_guard_enter\(&fatal_guard, cpu\);\n)/$1\ti386_atomic_guard_abandon();\n/'
# SM2: the panic path does not give the guard up.
mutate_static SM2 smp.c 's/(hal_cpu_panic_all\([^}]*?)\t\/\* Gives up the atomic guard[^\n]*\n\ti386_atomic_guard_abandon\(\);\n\n/$1/'
# SM3: the NMI path gives the guard up after the console waits are bounded.
mutate_static SM3 nmi.c 's/\t\t\/\* Gives up the atomic guard[^\n]*\n\t\ti386_atomic_guard_abandon\(\);\n\n//; s/(\t\ti386_bsp_cons_fatal\(\);\n)/$1\t\ti386_atomic_guard_abandon();\n/'
# SM4: the fault path does not give the guard up.
mutate_static SM4 int.c 's/\t\t\/\*\n\t\t \* Gives up the atomic guard.*?\*\/\n\t\ti386_atomic_guard_abandon\(\);\n\n//s'

echo "mutations: $n run, $survived survived"
[ "$survived" = 0 ]
