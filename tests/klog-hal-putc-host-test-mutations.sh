#!/bin/sh
# Mutation check of tests/klog-hal-putc-host-test.c.
#
#   sh tests/klog-hal-putc-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/klog.c; the test must
# FAIL (or abort) for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last
# line with the count; exits 1 if any mutation survived, did not apply or did
# not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/klog-hal-putc-mut}
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of klog.c and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/src/kern" "$WORK/$id/tests"
	cp "$ROOT/src/kern/klog.c" "$WORK/$id/src/kern/klog.c"
	cp "$ROOT/tests/klog-hal-putc-host-test.c" "$WORK/$id/tests/klog-hal-putc-host-test.c"
	perl -0pi -e "$expr" "$WORK/$id/src/kern/klog.c"
	if cmp -s "$ROOT/src/kern/klog.c" "$WORK/$id/src/kern/klog.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -g -Wall -Wextra -DKERN_UAPI_NATIVE -DKERN_TEST_KLOG_HELD \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$ROOT/include" -I"$WORK/$id/src" -I"$ROOT/src" \
	    "$WORK/$id/tests/klog-hal-putc-host-test.c" -o "$WORK/$id/test" \
	    >"$WORK/$id/build.log" 2>&1; then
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

# M1: the log's own records are mirrored through kernel_putc (they are recorded twice).
mutate M1 's/console_output = kern_log_console_current\(\);/console_output = __atomic_load_n(&kernel_putc, __ATOMIC_ACQUIRE);/'
# M2: the HAL's characters are recorded only while the log is quiet.
mutate M2 's/complete = klog_hal_line_putc\(&klog_hal_pool, &klog_hal_open\[cpu\]\[depth\], character\);/complete = 0;\n\tif (__atomic_load_n(&klog_quiet, __ATOMIC_ACQUIRE))\n\t\tcomplete = klog_hal_line_putc(&klog_hal_pool, &klog_hal_open[cpu][depth], character);/'
# M3: a quiet log draws the character on the console.
mutate M3 's/\tif \(quiet\) \{\n\t\ttext\[0\]/\tif (0) {\n\t\ttext[0]/'
# M4: a record does not bring the waiting lines in first.
mutate M4 's/(kern_log_write\(.*?)\tdrain_locked\(\);\n/$1/s'
# M5: a read of the log does not bring the waiting lines in.
mutate M5 's/(kern_log_snapshot\(.*?)\tdrain_locked\(\);\n/$1/s'
# M6: the lock is taken again by the CPU that holds it.
mutate M6 's/\t\tif \(held != 0 && owner_valid && klog_lock\.owner_cpu == cpu\)\n\t\t\tbreak;\n\n\t\t\/\* Takes the lock when it is free\. \*\/\n\t\tlocked = spin_trylock\(&klog_lock\);\n\t\tif \(locked\)\n\t\t\tbreak;\n\n\t\t\/\* Lets the holder.s release be seen on the next try\. \*\/\n\t\thal_atomic_relax/\t\tlocked = spin_trylock(&klog_lock);\n\t\tif (locked)\n\t\t\tbreak;\n\t\thal_atomic_relax/'
# M7: the depth is not limited.
mutate M7 's/if \(depth >= 2U\)/if (depth >= 200U)/'
# M8: the console routine that only draws goes through the HAL, which records.
mutate M8 's/\tif \(draw != NULL\) \{\n\t\tdraw\(character\);\n\t\treturn;/\tif (0) {\n\t\tdraw(character);\n\t\treturn;/'
# M9: a quiet log does not write the character to the debug console.
mutate M9 's/\t\tkern_platform_debug_write\(text\);\n//'
# M10: the characters that found no line are not counted as dropped.
mutate M10 's/\tif \(lost != 0U\) \{/\tif (0) {/'
# M11: the level is not given back.
mutate M11 's/__atomic_store_n\(&klog_hal_depth\[cpu\], \(uint8_t\)depth, __ATOMIC_RELAXED\);\n//'
# M12: the interrupts are not given back.
mutate M12 's/(\(uint8_t\)depth, __ATOMIC_RELAXED\);\n)\tif \(enabled\)\n\t\thal_irq_enable\(\);/$1/'
# M13: every CPU puts its characters into the same line.
mutate M13 's/&klog_hal_open\[cpu\]\[depth\]/&klog_hal_open[0][depth]/'
# M14: a missing routine is published.
mutate M14 's/\tif \(draw == NULL\)\n\t\treturn;\n\n\t\/\* The routines are visible/\t\/* The routine is visible/'
# M15: a record that must not wait leaves the waiting lines behind it.
mutate M15 's/(\/\* Appends the record to the ring, after the HAL.s lines that came before it\. \*\/\n)\tdrain_locked\(\);\n/$1/'
# M16: a fatal stop's text does not bring the waiting lines in first.
mutate M16 's/\t\/\* Brings the HAL.s waiting lines in first, when the lock is held for the ring\. \*\/\n\tif \(locked\)\n\t\tdrain_locked\(\);\n\n//'
# M17: a fatal stop's text goes before the waiting lines.
mutate M17 's/(\t\/\* Brings the HAL.s waiting lines in first[^\n]*\n\tif \(locked\)\n)\t\tdrain_locked\(\);\n\n(\t\/\* Appends the text to the ring\. \*\/\n\tappend_locked\(text, length\);\n)/$2\n$1\t\tdrain_locked();\n/'
# M18: the waiting lines are brought in without the lock (a holder on this CPU, or another CPU's hold).
mutate M18 's/(\t\/\* Brings the HAL.s waiting lines in first[^\n]*\n)\tif \(locked\)\n\t\tdrain_locked\(\);/$1\tdrain_locked();/'
# M19: the HAL's characters are drawn with the routine of the kernel's records (the NMI recursion).
mutate M19 's/\t\tif \(draw_hal != NULL\)\n\t\t\tdraw = draw_hal;\n//'
# M20: a console without a routine for the HAL's characters draws nothing of them.
mutate M20 's/\t\tif \(draw_hal != NULL\)\n\t\t\tdraw = draw_hal;/\t\tdraw = draw_hal;/'
# M21: the routine for the HAL's characters is not kept.
mutate M21 's/\t__atomic_store_n\(&klog_console_draw_hal, draw_hal, __ATOMIC_RELEASE\);\n//'
# M22: the kernel's own records are drawn with the routine for the HAL's characters.
mutate M22 's/(console_output = kern_log_console_current\(\);)/$1\n\tif (__atomic_load_n(&klog_console_draw_hal, __ATOMIC_ACQUIRE) != NULL)\n\t\tconsole_output = __atomic_load_n(&klog_console_draw_hal, __ATOMIC_ACQUIRE);/'

# M23: a replay does not bring the waiting lines into the ring first.
mutate M23 's/(\tlocked = take_fatal\(\);\n\tif \(locked\)\n)\t\tdrain_locked\(\);(\n\n\t\/\* Without the lock)/$1\t\t(void)0;$2/'
# M24: a replay counts one line too many from the end of the ring.
mutate M24 's/remaining = lines - \(unsigned\)\(ready - first\);/remaining = lines - (unsigned)(ready - first) + 1U;/'
# M25: a replay does not cut at the bytes asked for.
mutate M25 's/if \(\(klog_used - start\) \+ pool_bytes > bytes\)/if (0)/'
# M26: a replay takes the lock again when this CPU holds it already (see M6 for the record).
mutate M26 's/(take_fatal\(\n\tvoid\)\n\{.*?)\t\tif \(held != 0 && owner_valid && klog_lock\.owner_cpu == cpu\)\n\t\t\tbreak;\n/$1/s'
# M27: a replay waits without a limit for a lock another CPU holds.
mutate M27 's/(take_fatal\(\n\tvoid\)\n\{.*?)spins < KLOG_MIRROR_SPIN_MAX/$1spins < 0xffffffffU/s'
# M28: a replay without the lock does not read the lines that wait.
mutate M28 's/\tif \(!locked\)\n\t\tready = pool_ready_order\(order\);/\tif (!locked)\n\t\tready = 0;/'
# M29: a replay without the lock moves the waiting lines into the ring.
mutate M29 's/\tif \(!locked\)\n\t\tready = pool_ready_order\(order\);/\tif (!locked) {\n\t\tdrain_locked();\n\t\tready = pool_ready_order(order);\n\t}/'
# M30: a replay draws the waiting lines before the ring's.
mutate M30 's/(\tfor \(at = start; at < klog_used; at\+\+\) \{.*?\n\t\}\n)(\tfor \(index = first; index < ready; index\+\+\) \{\n\t\tslot = .*?\n\t\}\n)/$2$1/s'
# M31: the waiting lines are in the order of the slots, not of their sequence.
mutate M31 's/while \(other > 0U && slot_before\(/while (other > 0U \&\& 0 \&\& slot_before(/'
# M32: the waiting lines are counted one too few.
mutate M32 's/first = ready - \(size_t\)lines;/first = ready - (size_t)lines + 1U;/'
# M33: the ring's last line is not taken off its newline first (one line too few).
mutate M33 's/\t\tposition--;\n\twhile \(remaining/\twhile (remaining/'
# M34: the ring's start is read without its wrap.
mutate M34 's/\t\tput\(\(unsigned char\)klog_buffer\[\(klog_oldest \+ at\) % KLOG_CAPACITY\]\);/\t\tput((unsigned char)klog_buffer[at]);/'
# M35: the lock is not given back after a replay.
mutate M35 's/(\t\/\* Gives the lock back when it was taken\. \*\/\n\tif \(locked\)\n)\t\tspin_unlock\(&klog_lock\);(\n\n\t\/\* Reports how many bytes were drawn)/$1\t\t(void)0;$2/'

# M36: the hold of the log is not looked at.
mutate M36 's/\tif \(!held\)\n\t\treturn 0;/\tif (1)\n\t\treturn 0;/'
# M37: a held log holds also when every class is named.
mutate M37 's/\tif \(shown == KLOG_CLASSES_ALL\)\n\t\treturn 0;/\t(void)shown;/'
# M38: a held log draws the HAL's characters.
mutate M38 's/\t\} else if \(held_back\) \{\n\t\t__atomic_store_n\(&klog_debug_hidden_any, 1, __ATOMIC_RELAXED\);\n//'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
