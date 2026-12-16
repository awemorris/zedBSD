#!/bin/sh
# Mutation check of tests/text-putc-try-host-test.sh.
#
#   sh tests/text-putc-try-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in the function cut out of a driver
# (text_try_lock) or of the text layer (kern_text_kernel_putc_try); its test
# must FAIL (or abort, or time out) for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/text-putc-try-mut}
survived=0
n=0
mkdir -p "$WORK"

# cut SOURCE TYPE-LINE NAME OUT: the function's text.
cut_function() {
	awk -v ret="$2" -v fn="$3" '
		$0 == ret { held = $0; next }
		held != "" && $0 == fn "(" { print held; held = ""; on = 1 }
		held != "" { held = "" }
		on { print }
		on && /^}$/ { exit }
	' "$ROOT/$1" > "$4"
}

# mutate_lock ID PERL-EXPRESSION: on text_try_lock of every driver.
mutate_lock() {
	id=$1
	expr=$2
	n=$((n + 1))
	for src in src/drivers/generic/fb-text.c src/drivers/platform/pcat/graphics/text.c \
	    src/drivers/platform/pc98/graphics/text.c; do
		name=$(echo "$src" | tr '/.' '__')
		dir="$WORK/$id/$name"
		mkdir -p "$dir"
		cut_function "$src" "static int" text_try_lock "$dir/body.inc"
		cp "$dir/body.inc" "$dir/orig.inc"
		perl -0pi -e "$expr" "$dir/body.inc"
		if cmp -s "$dir/orig.inc" "$dir/body.inc"; then
			echo "$id: NOT APPLIED ($src)"
			survived=$((survived + 1))
			continue
		fi
		if ! cc -std=gnu11 -O1 -Wall -Wextra -fsanitize=address,undefined \
		    -fno-sanitize-recover=all -DTEXT_TRY_LOCK_BODY="\"$dir/body.inc\"" \
		    "$ROOT/tests/text-putc-try-host-test.c" -o "$dir/test" >"$dir/build.log" 2>&1; then
			echo "$id: DID NOT BUILD ($src)"
			survived=$((survived + 1))
			continue
		fi
		if timeout 20 "$dir/test" >"$dir/run.log" 2>&1; then
			echo "$id: SURVIVED ($src)"
			survived=$((survived + 1))
		else
			echo "$id: KILLED ($src)"
		fi
	done
}

# mutate_display ID PERL-EXPRESSION: on kern_text_kernel_putc_try.
mutate_display() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir="$WORK/$id/display"
	mkdir -p "$dir"
	cut_function src/kern/tty/text-display.c "void" kern_text_kernel_putc_try "$dir/body.inc"
	cp "$dir/body.inc" "$dir/orig.inc"
	perl -0pi -e "$expr" "$dir/body.inc"
	if cmp -s "$dir/orig.inc" "$dir/body.inc"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -I"$ROOT/include" -DTEXT_TRY_DISPLAY_BODY="\"$dir/body.inc\"" \
	    "$ROOT/tests/text-putc-try-display-host-test.c" -o "$dir/test" >"$dir/build.log" 2>&1; then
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

# M1: the owner is not checked (the lock this CPU holds is taken again).
mutate_lock M1 's/\t\theld = atomic_load_acquire\(&text_lock\.held\);\n\t\tif \(held != 0\) \{.*?\n\t\t\}\n\n/\n/s'
# M2: there is no limit (a lock another CPU keeps is waited for without end).
mutate_lock M2 's/spins < TEXT_TRY_LOCK_SPINS/1/'
# M3: a lock that is kept too long does not make the rest of the line skip it.
mutate_lock M3 's/\t__atomic_store_n\(&text_try_skip, 1, __ATOMIC_RELAXED\);\n//'
# M4: the mark is fixed: a take does not clear it.
mutate_lock M4 's/\t\t\t__atomic_store_n\(&text_try_skip, 0, __ATOMIC_RELAXED\);\n//'
# M5: the mark is not looked at: every character waits to the limit.
mutate_lock M5 's/\tif \(skip && character != .\\n.\)\n\t\treturn 0;\n//'
# M6: the end of a line does not try again.
mutate_lock M6 's/skip && character != .\\n./skip/'
# M7: a character that is skipped tries once more before it gives up (the mark is never read).
mutate_lock M7 's/skip = __atomic_load_n\(&text_try_skip, __ATOMIC_RELAXED\);/skip = 0;/'

# D1: the try form is not used: the character is drawn through putc.
mutate_display D1 's/drawn = table->putc_try\(character\);/table->putc(character);\n\tdrawn = 1;/'
# D2: a backend without the try form draws nothing.
mutate_display D2 's/\t\tkern_text_putc\(character\);\n\t\treturn;/\t\treturn;/'
# D3: a drawn character does not advance the generation.
mutate_display D3 's/\tif \(drawn\)\n\t\t__atomic_add_fetch\(&text_generation, 1U, __ATOMIC_RELEASE\);\n//'
# D4: a skipped character advances the generation.
mutate_display D4 's/\tif \(drawn\)\n//'
# D5: the observers are told of a drawn character.
mutate_display D5 's/(__atomic_add_fetch\(&text_generation, 1U, __ATOMIC_RELEASE\);)/$1\n\t\ttext_changed();/'
# D6: a missing backend is called through.
mutate_display D6 's/\tif \(table == NULL\)\n\t\treturn;\n//'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
