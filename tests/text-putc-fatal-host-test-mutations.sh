#!/bin/sh
# Mutation check of tests/text-putc-fatal-host-test.sh and the pc98 part of
# tests/fatal-lock-try-host-test.sh.
#
#   sh tests/text-putc-fatal-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in the PC-98 text driver (a copy of
# text.c or backend.c); the test must FAIL (or abort, or time out) for it.
# Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits
# 1 if any mutation survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/text-putc-fatal-mut}
TEXT=src/drivers/platform/pc98/graphics/text.c
BACKEND=src/drivers/platform/pc98/graphics/backend.c
survived=0
n=0
mkdir -p "$WORK"

# cut TYPE-LINE NAME FILE OUT: the function's text.
cut_function() {
	awk -v ret="$1" -v fn="$2" '
		$0 == ret { held = $0; next }
		held != "" && $0 == fn "(" { print held; held = ""; on = 1 }
		held != "" { held = "" }
		on { print }
		on && /^}$/ { exit }
	' "$3" > "$4"
}

# mutate_lock ID PERL-EXPRESSION: on fatal_lock_try, run by fatal-lock-try-host-test.c.
mutate_lock() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir="$WORK/$id"
	mkdir -p "$dir"
	cut_function "static void" fatal_lock_try "$ROOT/$TEXT" "$dir/body.inc"
	cp "$dir/body.inc" "$dir/orig.inc"
	perl -0pi -e "$expr" "$dir/body.inc"
	if cmp -s "$dir/orig.inc" "$dir/body.inc"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -DFATAL_LOCK_TRY_BODY="\"$dir/body.inc\"" \
	    "$ROOT/tests/fatal-lock-try-host-test.c" -o "$dir/test" >"$dir/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$dir/test" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# mutate_putc ID PERL-EXPRESSION: on text_putc_fatal, run by text-putc-fatal-host-test.c.
mutate_putc() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir="$WORK/$id"
	mkdir -p "$dir"
	cut_function "static void" text_putc_fatal "$ROOT/$TEXT" "$dir/body.inc"
	cp "$dir/body.inc" "$dir/orig.inc"
	perl -0pi -e "$expr" "$dir/body.inc"
	if cmp -s "$dir/orig.inc" "$dir/body.inc"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -DTEXT_PUTC_FATAL_BODY="\"$dir/body.inc\"" \
	    "$ROOT/tests/text-putc-fatal-host-test.c" -o "$dir/test" >"$dir/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 20 "$dir/test" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# mutate_wiring ID FILE PERL-EXPRESSION: on a copy of the driver's text.c or backend.c, run by the wiring check.
mutate_wiring() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	dir="$WORK/$id"
	mkdir -p "$dir/tree/src/drivers/platform/pc98/graphics"
	cp "$ROOT/$TEXT" "$dir/tree/$TEXT"
	cp "$ROOT/$BACKEND" "$dir/tree/$BACKEND"
	cp "$dir/tree/$file" "$dir/orig"
	perl -0pi -e "$expr" "$dir/tree/$file"
	if cmp -s "$dir/orig" "$dir/tree/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if TEXT_PUTC_FATAL_TREE="$dir/tree" timeout 60 sh "$ROOT/tests/text-putc-fatal-host-test.sh" "$dir/work" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# F1: the owner is not checked (the lock this CPU holds is taken again).
mutate_lock F1 's/\t\theld = atomic_load_acquire\(&text_lock\.held\);\n\t\tif \(held != 0\) \{.*?\n\t\t\}\n\n/\n/s'
# F2: there is no limit (a lock another CPU keeps is waited for without end).
mutate_lock F2 's/spins < TEXT_FATAL_LOCK_SPINS/spins < 1/'
# F3: a lock kept too long does not make the later characters go without it.
mutate_lock F3 's/\ttext_fatal_lockless = 1;\n//'
# F4: a lock found stuck before is tried again.
mutate_lock F4 's/\tif \(text_fatal_lockless\)\n\t\treturn;\n//'
# F5: a lock that was taken is not reported as taken (it is never given back).
mutate_lock F5 's/\t\t\t\*locked = 1;\n//'
# F6: a lock this CPU holds is reported as taken.
mutate_lock F6 's/(owner_cpu == cpu\)\n\t\t\t\t)return;/$1\{ *locked = 1; return; \}/'

# P1: the lock is not given back.
mutate_putc P1 's/\tif \(locked\)\n\t\tspin_unlock\(&text_lock\);\n//'
# P2: the lock is given back even when it was not taken.
mutate_putc P2 's/\tif \(locked\)\n\t\tspin_unlock/\tspin_unlock/'
# P3: the character is not written.
mutate_putc P3 's/\tput_byte_locked\(character & 0xff\);\n//'
# P4: the whole int goes to the writer, not the low byte.
mutate_putc P4 's/character & 0xff/character/'
# P5: the lock is not asked for.
mutate_putc P5 's/\tfatal_lock_try\(&locked\);\n/\tlocked = 0;\n/'
# P6: the character is written before the lock is asked for.
mutate_putc P6 's/(\tfatal_lock_try\(&locked\);\n)\n(\tput_byte_locked\(character & 0xff\);\n)/$2$1/'

# W1: the operations table has no fatal form.
mutate_wiring W1 "$TEXT" 's/\t\.putc_fatal = text_putc_fatal,\n//'
# W2: the operations table has no try form.
mutate_wiring W2 "$TEXT" 's/\t\.putc_try = text_putc_try,\n//'
# W3, W4: the locking writer is published again, from the text layer or from the backend.
mutate_wiring W3 "$TEXT" 's/kern_log_console_publish\(kern_text_kernel_putc, kern_text_kernel_putc_try\)/kern_log_console_publish(drv_pc98_text_putc, kern_text_kernel_putc_try)/'
mutate_wiring W4 "$BACKEND" 's/kern_log_console_publish\(kern_text_kernel_putc, kern_text_kernel_putc_try\)/kern_log_console_publish(drv_pc98_text_putc, kern_text_kernel_putc_try)/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
