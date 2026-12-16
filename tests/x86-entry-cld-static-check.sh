#!/bin/sh
# Static check that every x86 kernel entry clears the direction flag before C runs.
#
#   sh tests/x86-entry-cld-static-check.sh [ROOT]
#
# The CPU leaves EFLAGS.DF as the interrupted code had it (an interrupt gate
# does not clear it), and C code needs DF=0 as the ABI requires.  Checks:
#   i386   src/hal/i386/trap.S: general_int_handler has a cld before its only
#          call; every other path jumps to it and nothing else calls C.
#   x86_64 src/hal/x86_64/trap.S: the common entry and the paranoid entry
#          (when present) have a cld before their first call to int_handler.
#          Both the layout with the SAVE_AND_CALL macro and the one with the
#          _kgs and paranoid entries are accepted.
#   both   trap.S has no string instruction before the cld could run.
#   x86_64 descriptor.c: the SYSCALL flag mask (FMASK) has DF (0x400).
#   Where a built vmunix exists (build/*/vmunix, build/*/*/vmunix) the
#          disassembly is checked the same way; it is skipped otherwise.
# Prints `PASS: ...` / `FAIL: ...` per check and exits 1 on any FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
I386=$ROOT/src/hal/i386/trap.S
X64=$ROOT/src/hal/x86_64/trap.S
DESC=$ROOT/src/hal/x86_64/descriptor.c
fails=0

ok() { echo "PASS: $1"; }
ng() { echo "FAIL: $1"; fails=$((fails + 1)); }

# code FILE: prints the assembler source without comments, as `LINE: text`.
code() {
	awk '
	{
		line = $0; out = ""
		while (length(line) > 0) {
			if (inc) {
				i = index(line, "*/")
				if (i == 0) { line = ""; break }
				line = substr(line, i + 2); inc = 0
			} else {
				i = index(line, "/*")
				if (i == 0) { out = out line; line = ""; break }
				out = out substr(line, 1, i - 1)
				line = substr(line, i + 2); inc = 1
			}
		}
		sub(/[ \t]*#.*$/, "", out)
		sub(/[ \t]*;[ \t]*$/, "", out)
		if (out ~ /[^ \t]/)
			print NR ": " out
	}' "$1"
}

# cld_before_call FILE START-REGEX: from the first code line matching START,
# the first call to int_handler must come after a cld line.
cld_before_call() {
	code "$1" | awk -v start="$2" '
	!seen && $0 ~ start { seen = 1; next }
	seen && $0 ~ /^[0-9]+:[ \t]*cld[ \t]*$/ { cld = 1 }
	seen && $0 ~ /^[0-9]+:[ \t]*call[ \t]+(EXT_C\()?int_handler/ { print (cld ? "yes" : "no"); done = 1; exit }
	END { if (!done) print "none" }'
}

has_label() { code "$1" | grep -Eq "^[0-9]+:[[:space:]]*$2"; }

# no_string_insn FILE: no string instruction at all in the assembler source.
no_string_insn() {
	! code "$1" | grep -Eq '^[0-9]+:[[:space:]]*(rep[a-z]*|movs[bwlq]?|stos[bwlq]?|lods[bwlq]?|scas[bwlq]?|cmps[bwlq]?|ins[bwl]?|outs[bwl]?)([[:space:]]|$)'
}

check_entry() {
	name=$1; file=$2; start=$3
	case $(cld_before_call "$file" "$start") in
	yes) ok "$name: cld before the call to int_handler" ;;
	no) ng "$name: no cld before the call to int_handler" ;;
	*) ng "$name: the call to int_handler was not found" ;;
	esac
}

# i386
if [ ! -f "$I386" ]; then
	ng "i386: $I386 is missing"
else
	check_entry "i386 general_int_handler" "$I386" '^[0-9]+:[ \t]*general_int_handler:'
	n=$(code "$I386" | grep -Ec '^[0-9]+:[[:space:]]*(call|lcall)([[:space:]]|$)')
	if [ "$n" -eq 1 ]; then ok "i386: one call in trap.S"; else ng "i386: $n calls in trap.S (want 1)"; fi
	n=$(code "$I386" | grep -Ec '^[0-9]+:[[:space:]]*iret')
	if [ "$n" -eq 1 ]; then ok "i386: one iret in trap.S"; else ng "i386: $n iret in trap.S (want 1)"; fi
	if code "$I386" | grep -E '^[0-9]+:[[:space:]]*(jmp|jmpl|ljmp|j[a-z]+)[[:space:]]' | grep -Evq 'jmp[[:space:]]+general_int_handler'; then
		ng "i386: a jump in trap.S leaves the common path"
	else
		ok "i386: every jump goes to general_int_handler"
	fi
	if no_string_insn "$I386"; then ok "i386: no string instruction in trap.S"; else ng "i386: string instruction in trap.S"; fi
fi

# x86_64
if [ ! -f "$X64" ]; then
	ng "x86_64: $X64 is missing"
else
	if has_label "$X64" 'amd64_common_interrupt_kgs:'; then
		check_entry "x86_64 amd64_common_interrupt_kgs" "$X64" '^[0-9]+:[ \t]*amd64_common_interrupt_kgs:'
		if has_label "$X64" 'amd64_paranoid_interrupt:'; then
			check_entry "x86_64 amd64_paranoid_interrupt" "$X64" '^[0-9]+:[ \t]*amd64_paranoid_interrupt:'
		else
			ng "x86_64: amd64_paranoid_interrupt is missing"
		fi
	elif has_label "$X64" 'amd64_common_interrupt:'; then
		check_entry "x86_64 SAVE_AND_CALL" "$X64" '^[0-9]+:[ \t]*[.]macro[ \t]+SAVE_AND_CALL'
		if code "$X64" | awk '/amd64_common_interrupt:/ { f = 1; next } f { print; exit }' | grep -q 'SAVE_AND_CALL'; then
			ok "x86_64: amd64_common_interrupt uses SAVE_AND_CALL"
		else
			ng "x86_64: amd64_common_interrupt does not use SAVE_AND_CALL"
		fi
		if has_label "$X64" 'amd64_paranoid_interrupt:'; then
			check_entry "x86_64 amd64_paranoid_interrupt" "$X64" '^[0-9]+:[ \t]*amd64_paranoid_interrupt:'
		fi
	else
		ng "x86_64: no common interrupt entry found"
	fi
	if no_string_insn "$X64"; then ok "x86_64: no string instruction in trap.S"; else ng "x86_64: string instruction in trap.S"; fi
fi

# SYSCALL flag mask
if [ ! -f "$DESC" ]; then
	ng "x86_64: $DESC is missing"
else
	mask=$(grep -E 'asm_write_msr\(AMD64_MSR_FMASK,' "$DESC" | head -n 1 | sed -E 's/.*AMD64_MSR_FMASK,[[:space:]]*(0[xX][0-9a-fA-F]+).*/\1/')
	case $mask in
	0[xX]*)
		if [ $(( mask & 0x400 )) -ne 0 ]; then ok "x86_64: FMASK $mask has DF"; else ng "x86_64: FMASK $mask has no DF"; fi ;;
	*) ng "x86_64: FMASK constant not found in descriptor.c" ;;
	esac
fi

# Built kernels.
if command -v objdump >/dev/null 2>&1; then
	for k in "$ROOT"/build/*/vmunix "$ROOT"/build/*/*/vmunix; do
		[ -f "$k" ] || continue
		arch=$(objdump -f "$k" 2>/dev/null | sed -n 's/^architecture: \([^,]*\),.*/\1/p')
		case $arch in
		i386) syms="general_int_handler" ;;
		i386:x86-64) syms="amd64_common_interrupt amd64_common_interrupt_kgs amd64_paranoid_interrupt" ;;
		*) continue ;;
		esac
		for s in $syms; do
			dis=$(objdump -d --disassemble="$s" "$k" 2>/dev/null)
			echo "$dis" | grep -q "<$s>:" || continue
			r=$(echo "$dis" | awk '
				/[ \t]cld[ \t]*$/ { cld = 1 }
				/[ \t]call[a-z]*[ \t].*<int_handler>/ { print (cld ? "yes" : "no"); done = 1; exit }
				END { if (!done) print "none" }')
			case $r in
			yes) ok "${k#$ROOT/}: $s has cld before the call" ;;
			no) ng "${k#$ROOT/}: $s has no cld before the call" ;;
			*) echo "SKIP: ${k#$ROOT/}: $s has no direct call to int_handler" ;;
			esac
		done
	done
fi

if [ "$fails" -ne 0 ]; then
	echo "x86-entry-cld-static-check: $fails FAIL"
	exit 1
fi
echo "x86-entry-cld-static-check: all PASS"
