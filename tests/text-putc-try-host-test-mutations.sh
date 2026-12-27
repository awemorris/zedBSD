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

# limit SOURCE: the value of TEXT_TRY_LOCK_SPINS the driver defines.
limit() {
	sed -n 's/^#define TEXT_TRY_LOCK_SPINS[[:space:]]*\([0-9]*\)U.*/\1/p' "$ROOT/$1" | head -n 1
}

# mutate_limit ID SPINS: the driver's limit is replaced; the test must refuse to build or run.
mutate_limit() {
	id=$1
	spins=$2
	n=$((n + 1))
	for src in src/drivers/generic/fb-text.c src/drivers/platform/pcat/graphics/text.c \
	    src/drivers/platform/pc98/graphics/text.c; do
		name=$(echo "$src" | tr '/.' '__')
		dir="$WORK/$id/$name"
		mkdir -p "$dir"
		cut_function "$src" "static int" text_try_lock "$dir/body.inc"
		if cc -std=gnu11 -O1 -Wall -Wextra -fsanitize=address,undefined \
		    -fno-sanitize-recover=all -DTEXT_TRY_LOCK_SPINS="${spins}U" \
		    -DTEXT_TRY_LOCK_BODY="\"$dir/body.inc\"" \
		    "$ROOT/tests/text-putc-try-host-test.c" -o "$dir/test" >"$dir/build.log" 2>&1 &&
		    timeout 60 "$dir/test" >"$dir/run.log" 2>&1; then
			echo "$id: SURVIVED ($src)"
			survived=$((survived + 1))
		else
			echo "$id: KILLED ($src)"
		fi
	done
}

# mutate_wrapper ID DRIVER PERL-EXPRESSION: on the function that draws the HAL's character in
# one driver (fb, pcat or pc98).
mutate_wrapper() {
	id=$1
	which=$2
	expr=$3
	n=$((n + 1))
	case $which in
	fb) src=src/drivers/generic/fb-text.c; type="static int"; fn=text_putc_try ;;
	pcat) src=src/drivers/platform/pcat/graphics/text.c; type="static int"; fn=text_putc_try ;;
	pc98) src=src/drivers/platform/pc98/graphics/text.c; type="static int"; fn=text_putc_try ;;
	esac
	dir="$WORK/$id/$which"
	mkdir -p "$dir"
	cut_function "$src" "$type" "$fn" "$dir/body.inc"
	# The framebuffer console sends to the line through a function of its own.
	if [ "$which" = fb ]; then
		cut_function "$src" "static void" line_putc "$dir/line.inc"
		cat "$dir/line.inc" "$dir/body.inc" > "$dir/all.inc"
		cp "$dir/all.inc" "$dir/body.inc"
	fi
	cp "$dir/body.inc" "$dir/orig.inc"
	perl -0pi -e "$expr" "$dir/body.inc"
	if cmp -s "$dir/orig.inc" "$dir/body.inc"; then
		echo "$id: NOT APPLIED ($which)"
		survived=$((survived + 1))
		return
	fi
	flag=$(echo "TEST_$which" | tr 'a-z' 'A-Z')
	if ! cc -std=gnu11 -O1 -Wall -Wextra -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -D"$flag" -DTEXT_PUTC_TRY_BODY="\"$dir/body.inc\"" \
	    "$ROOT/tests/text-putc-try-wrapper-host-test.c" -o "$dir/test" >"$dir/build.log" 2>&1; then
		echo "$id: DID NOT BUILD ($which)"
		survived=$((survived + 1))
		return
	fi
	if timeout 20 "$dir/test" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED ($which)"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($which)"
	fi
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
		spins=$(limit "$src")
		cp "$dir/body.inc" "$dir/orig.inc"
		perl -0pi -e "$expr" "$dir/body.inc"
		if cmp -s "$dir/orig.inc" "$dir/body.inc"; then
			echo "$id: NOT APPLIED ($src)"
			survived=$((survived + 1))
			continue
		fi
		if ! cc -std=gnu11 -O1 -Wall -Wextra -fsanitize=address,undefined \
		    -fno-sanitize-recover=all -DTEXT_TRY_LOCK_SPINS="${spins}U" \
		    -DTEXT_TRY_LOCK_BODY="\"$dir/body.inc\"" \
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

# mutate_display ID PERL-EXPRESSION: on kern_text_kernel_putc_try and the functions beside it.
mutate_display() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir="$WORK/$id/display"
	mkdir -p "$dir"
	cut_function src/kern/tty/text-display.c "void" kern_text_kernel_putc_try "$dir/body.inc"
	cut_function src/kern/tty/text-display.c "int" kern_text_try_dropped "$dir/dropped.inc"
	cut_function src/kern/tty/text-display.c "void" kern_text_fatal_draw_begin "$dir/begin.inc"
	cut_function src/kern/tty/text-display.c "void" kern_text_reveal_fatal "$dir/reveal.inc"
	cat "$dir/dropped.inc" "$dir/begin.inc" "$dir/reveal.inc" >> "$dir/body.inc"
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

# M8: a lock this CPU holds is reported as another CPU's.
mutate_lock M8 's/return TEXT_TRY_SELF;/return 0;/'
# M9: the wait does not pause.
mutate_lock M9 's/\t\tatomic_spin_hint\(\);\n//'
# M10, M11: the limit is a hundred thousand tries, or one.
mutate_limit M10 100000
mutate_limit M11 1

# W1: the lock is not given back.
mutate_wrapper W1 fb 's/\tspin_unlock\(&text_lock\);\n//'
mutate_wrapper W2 pcat 's/\tspin_unlock\(&text_lock\);\n//'
mutate_wrapper W3 pc98 's/\tspin_unlock\(&text_lock\);\n//'
# W4: the character is not written.
mutate_wrapper W4 fb 's/\tputc_locked\(character\);\n//'
mutate_wrapper W5 pcat 's/\tputc_locked\(character\);\n//'
mutate_wrapper W6 pc98 's/\tput_byte_locked\(character & 0xff\);\n//'
# W7: a character left off the screen is left off the serial line too (PC/AT).
mutate_wrapper W7 pcat 's/\t\tdrv_pcat_serial_mirror\(character\);\n//'
# W8: the end of a line is not pushed out of the write-combining buffers.
mutate_wrapper W9 pcat 's/\tif \(character == .\\n.\)\n\t\tkern_io_write_barrier\(\);\n//'
# W10: before the console is published, the character is drawn.
mutate_wrapper W10 fb 's/\tif \(!published\)\n\t\treturn 0;\n//'
# W11: a processor inside the console does not send the character to the serial line.
mutate_wrapper W11 fb 's/\t\tline_putc\(character\);\n//'
# W12: a processor inside the console takes the lock again as if it had it.
mutate_wrapper W12 pcat 's/locked != 1/locked == 0/'
mutate_wrapper W13 pc98 's/locked != 1/locked == 0/'
mutate_wrapper W14 fb 's/locked == TEXT_TRY_SELF/locked == 12345/'
# W15: another processor's hold also sends the character to the serial line without the lock.
mutate_wrapper W15 fb 's/\tif \(!locked\)\n\t\treturn 0;\n/\tif (!locked) {\n\t\ttext_board->serial_write(character);\n\t\treturn 0;\n\t}\n/'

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

# X1: a skipped character is not remembered.
mutate_display X1 's/\tif \(!drawn\)\n\t\t__atomic_store_n\(&text_try_dropped, 1, __ATOMIC_RELEASE\);\n//'
# X2: a drawn character is remembered as skipped too.
mutate_display X2 's/\tif \(!drawn\)\n(\t\t__atomic_store_n\(&text_try_dropped, 1, __ATOMIC_RELEASE\);\n)/$1/'
# X3: the mark is never reported.
mutate_display X3 's/return __atomic_load_n\(&text_try_dropped, __ATOMIC_ACQUIRE\) != 0;/return 0;/'
# X4: the begin does not set its mark.
mutate_display X4 's/\t__atomic_store_n\(&text_fatal_draw, 1, __ATOMIC_RELEASE\);\n//'
# X5: the characters do not go through the fatal form after the begin.
mutate_display X5 's/if \(__atomic_load_n\(&text_fatal_draw, __ATOMIC_ACQUIRE\) != 0 && table->putc_fatal != NULL\)/if (0)/'
# X6: the fatal form is used without looking whether the backend has it.
mutate_display X6 's/ && table->putc_fatal != NULL\) \{/) {/'
# X7: showing the console for a stop begins the fatal drawing too (the way main.c shows it).
mutate_display X7 's/(\ttable = ops\(\);\n\tif \(table == NULL\)\n\t\treturn;\n\n\t\/\* The fatal form when)/\t__atomic_store_n(&text_fatal_draw, 1, __ATOMIC_RELEASE);\n$1/'
# X8: the fatal form advances the generation as a drawn character does.
mutate_display X8 's/(\t\ttable->putc_fatal\(character\);\n)/$1\t\t__atomic_add_fetch(&text_generation, 1U, __ATOMIC_RELEASE);\n/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
