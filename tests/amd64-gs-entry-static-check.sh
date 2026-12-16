#!/bin/sh
# Static check of how the x86_64 entry and return paths treat the GS base.
#
#   sh tests/amd64-gs-entry-static-check.sh [ROOT]
#
# The kernel reads its per-CPU state through GS, and a user program can load
# GS itself.  The promises that keep the kernel on its own base live in the
# assembly of the entry and return paths, which no host test runs; this reads
# the sources.  Prints `ok: ...` or `FAIL: ...` per check and `PASS` or `FAIL`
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

# norm FILE: the instructions and labels of an assembly file, one per line, without comments,
# directives and preprocessor lines; a label sharing its line with an instruction is split off.
norm() {
	awk '
	{
		line = $0
		out = ""
		while (1) {
			if (incomment) {
				i = index(line, "*/")
				if (i == 0) { line = ""; break }
				line = substr(line, i + 2)
				incomment = 0
				continue
			}
			i = index(line, "/*")
			if (i == 0) break
			out = out substr(line, 1, i - 1)
			line = substr(line, i + 2)
			incomment = 1
		}
		out = out line
		gsub(/^[ \t]+/, "", out)
		gsub(/[ \t]+$/, "", out)
		gsub(/[ \t]+/, " ", out)
		if (out == "") next
		if (out ~ /^#/) next
		while (match(out, /^[^ :]+:/)) {
			print substr(out, 1, RLENGTH)
			out = substr(out, RLENGTH + 1)
			gsub(/^ +/, "", out)
		}
		if (out == "") next
		if (out ~ /^\./) next
		print out
	}' "$1"
}

# asmcheck FILE FILENAME: the analysis of one normalized assembly file; prints ok/FAIL lines.
asmcheck() {
	norm "$1" | awk -v name="$2" '
	function islabel(s) { return s ~ /:$/ }
	function prevI(i) { i--; while (i > 0 && islabel(L[i])) i--; return i }
	function nextI(i) { i++; while (i <= n && islabel(L[i])) i++; return i }
	function find(s, i) { for (i = 1; i <= n; i++) if (L[i] == s) return i; return 0 }
	function report(good, what) { print (good ? "ok: " : "FAIL: ") name ": " what }
	# seq(I, STRING): the lines from I on equal the " ; "-separated STRING, labels included.
	function seq(i, s,    k, m, E) {
		m = split(s, E, " ; ")
		for (k = 1; k <= m; k++)
			if (L[i + k - 1] != E[k]) return 0
		return 1
	}
	# toswap(LABEL, FROM): from the first such label at or after line FROM to the first return, an exchange of the base happens.
	function toswap(label, from,    i, j) {
		for (i = from; i <= n; i++) if (L[i] == label ":") break
		if (i > n) return 0
		for (j = i; j <= n; j++) {
			if (L[j] == "swapgs") return 1
			if (L[j] == "iretq" || L[j] == "sysretq") return 0
		}
		return 0
	}
	{ L[++n] = $0 }
	END {
		sysret = 0; sysret_bad = 0
		swapped = 0; unswapped = 0; unswapped_bad = 0
		for (i = 1; i <= n; i++) {
			if (L[i] == "sysretq") {
				sysret++
				if (L[prevI(i)] != "swapgs") sysret_bad++
			}
			if (L[i] == "iretq") {
				p = prevI(i)
				if (L[p] == "swapgs") { swapped++; continue }
				unswapped++
				# An iretq with no exchange before it must be the one the code segment (or the
				# paranoid flag) test skips the exchange for.
				for (j = i; j > 0; j--) if (L[j] ~ /^j(ne|nz) /) break
				good = 0
				if (j > 0) {
					split(L[j], J, " ")
					t = J[2]; sub(/[fb]$/, "", t)
					c = L[prevI(j)]
					good = (c == "testb $3, 8(%rsp)" || c == "testl %r12d, %r12d") && toswap(t, j)
					for (k = j; k < i; k++) if (L[k] == "swapgs") good = 0
				}
				if (!good) unswapped_bad++
			}
		}
		if (name == "trap.S") {
			report(sysret == 1 && sysret_bad == 0, "the SYSRETQ is right after a SWAPGS")
			report(swapped == 2, "two IRETQs return to ring 3 right after a SWAPGS")
			report(unswapped == 2 && unswapped_bad == 0, "the two other IRETQs are those a ring or flag test skips the SWAPGS for")
		} else {
			report(sysret == 0, "no SYSRETQ")
			report(swapped == 2 && unswapped == 0, "both IRETQs are right after a SWAPGS")
		}

		# Interrupts are off before the exchange that leaves the kernel.
		for (i = 1; i <= n; i++) {
			if (L[i] == "swapgs" && L[nextI(i)] ~ /^(iretq|sysretq)$/) {
				p = prevI(i)
				pp = prevI(p)
				# The SWAPGS of a ring test is reached by a jump that comes after the CLI;
				# the others have the CLI in sight.
				cli_ok = (L[p] == "cli" || L[p] == "movq 40(%rsp), %rsp" && L[pp] == "cli")
				if (!cli_ok) {
					cli_ok = 0
					for (j = i; j > 0; j--) if (L[j] == "cli") { cli_ok = 1; break } else if (L[j] == "swapgs" && j != i) break
				}
				report(cli_ok, "a CLI precedes the SWAPGS at instruction " i)
			}
		}

		if (name == "trap.S") {
			# Both handlers of int_handler turn interrupts off as they return.
			calls = 0; calls_bad = 0
			for (i = 1; i <= n; i++) if (L[i] == "call int_handler") {
				calls++
				if (!seq(i + 1, "movq %rbx, %rsp ; cli")) calls_bad++
			}
			report(calls == 2 && calls_bad == 0, "interrupts go off right after each call of int_handler")

			# The ordinary entry exchanges the base only from ring 3, then fences.
			a = find("amd64_common_interrupt:")
			report(a > 0 && seq(a + 1, "testb $3, 24(%rsp) ; jz 1f ; swapgs ; 1: ; lfence ; amd64_common_interrupt_kgs:"), "the ordinary entry tests the code segment, exchanges for ring 3 only, and fences")

			# The SYSCALL entry exchanges before its first GS-relative access and joins past the test.
			s = find("amd64_syscall_fast_entry:")
			first_gs = 0
			for (i = s + 1; i <= n; i++) if (L[i] ~ /%gs:/) { first_gs = i; break }
			sw = s > 0 ? nextI(s) : 0
			report(s > 0 && L[sw] == "swapgs" && first_gs > sw, "the SYSCALL entry begins with SWAPGS, before its first %gs: access")
			j = 0
			for (i = s; i > 0 && i <= n; i++) if (L[i] == "jmp amd64_common_interrupt_kgs") { j = i; break }
			report(j > 0 && j > first_gs, "the SYSCALL entry jumps to the join past the code segment test")
			kgs = 0
			for (i = 1; i <= n; i++) if (L[i] ~ /^jmp amd64_common_interrupt_kgs$/) kgs++
			report(kgs == 2, "only the SYSCALL entry and the debug entry jump past the code segment test")
			kgs = 0
			for (i = 1; i <= n; i++) if (L[i] ~ /amd64_common_interrupt_kgs/ && !islabel(L[i])) kgs++
			report(kgs == 2, "nothing else refers to the join label")

			# The debug entry runs on its own stack; from ring 3 it exchanges the base before its first GS-relative
			# access, moves the frame to the kernel stack the ordinary gates use and joins past the code segment test.
			d = find(".Lfault1:")
			report(d > 0 && seq(d + 1, "testb $3, 8(%rsp) ; jz .Ldebug_kernel ; swapgs ; lfence ; pushq %rax ; pushq %rdx ; movq %gs:AMD64_PERCPU_SYSCALL_RSP, %rax ; andq $-16, %rax"), "the debug entry tests the code segment, exchanges the base for ring 3 only, fences, and then reads the kernel stack top")
			report(d > 0 && seq(d + 9, "movq 48(%rsp), %rdx ; movq %rdx, -8(%rax) ; movq 40(%rsp), %rdx ; movq %rdx, -16(%rax) ; movq 32(%rsp), %rdx ; movq %rdx, -24(%rax) ; movq 24(%rsp), %rdx ; movq %rdx, -32(%rax) ; movq 16(%rsp), %rdx ; movq %rdx, -40(%rax) ; movq $0, -48(%rax) ; movq $INT_DEBUG, -56(%rax)"), "the debug entry copies the five words the CPU pushed to the kernel stack and puts the error code and the vector under them")
			report(d > 0 && seq(d + 21, "movq %rsp, %rdx ; leaq -56(%rax), %rsp ; movq 8(%rdx), %rax ; movq (%rdx), %rdx ; jmp amd64_common_interrupt_kgs ; .Ldebug_kernel: ; pushq $0 ; pushq $INT_DEBUG ; jmp amd64_paranoid_interrupt"), "the debug entry switches to the kernel stack and joins past the code segment test, and from ring 0 enters through the paranoid entry")
			sti = 0
			for (i = 1; i <= n; i++) if (L[i] == "sti") sti++
			report(sti == 0, "no entry enables interrupts")

			# The paranoid entry reads the base, exchanges it only when it is the user one, and fences.
			p = find("amd64_paranoid_interrupt:")
			report(p > 0 && seq(p + 1, "PUSH_REGS ; cld ; movl $AMD64_MSR_GS_BASE, %ecx ; rdmsr ; xorl %r12d, %r12d ; testl %edx, %edx ; js 1f ; swapgs ; movl $1, %r12d ; 1: ; lfence"), "the paranoid entry saves the registers, reads the GS base and exchanges it only when it is not negative")

			# The paranoid exit exchanges back by the flag and always returns by IRETQ.
			cl = 0
			for (i = p; i <= n; i++) if (L[i] == "call int_handler") { cl = i; break }
			report(cl > 0 && seq(cl + 1, "movq %rbx, %rsp ; cli ; testl %r12d, %r12d ; jnz 2f ; POP_REGS ; addq $16, %rsp ; iretq ; 2: ; POP_REGS ; addq $16, %rsp ; swapgs ; amd64_paranoid_user_iretq: ; iretq"), "the paranoid exit exchanges back by the flag and returns by IRETQ")

			# The common exit.
			c = find("amd64_common_interrupt_kgs:")
			ci = 0
			for (i = c; i <= n; i++) if (L[i] == "call int_handler") { ci = i; break }
			report(ci > 0 && seq(ci + 1, "movq %rbx, %rsp ; cli ; cmpq $INT_SYSCALL_FAST, FRAME_VECTOR(%rsp) ; je amd64_sysret ; POP_REGS ; addq $16, %rsp ; testb $3, 8(%rsp) ; jnz 3f ; iretq ; 3: ; swapgs ; amd64_user_return_iretq: ; iretq"), "the common exit tests the code segment of the frame and exchanges for ring 3 only")

			# The SYSRETQ path: the stack of the user is loaded with interrupts off, then the exchange.
			report(find("amd64_user_return_sysretq:") > 0 && seq(find("amd64_user_return_sysretq:") - 3, "cli ; movq 40(%rsp), %rsp ; swapgs ; amd64_user_return_sysretq: ; sysretq"), "the SYSRETQ path turns interrupts off, loads the stack and exchanges")

			# A fault on a return to ring 3 is fatal, after the exchange back.
			f = find(".Luser_return_fault:")
			report(f > 0 && seq(f + 1, "swapgs ; lfence ; movq %rsp, %rdi ; andq $-16, %rsp ; call amd64_user_return_fault ; testq %rax, %rax ; jz .Luser_return_stop ; movq %rax, %rsp ; jmp .Lcommon_dispatch ; .Luser_return_stop: ; ud2"), "a fault on a return to ring 3 exchanges back, and either rejoins the common dispatch with the frame it is given or stops the kernel")
			labels[1] = "amd64_user_return_iretq"; labels[2] = "amd64_user_return_sysretq"
			labels[3] = "amd64_user_task_iretq"; labels[4] = "amd64_user_frame_iretq"; labels[5] = "amd64_paranoid_user_iretq"
			for (k = 1; k <= 5; k++) {
				lk = labels[k]
				g = find("leaq " lk "(%rip), %rdx")
				report(g > 0 && L[g + 1] == "cmpq %rdx, %rax" && L[g + 2] == "je .Luser_return_fault", "the entry compares the faulting address with " lk)
			}
			g = find("testb $3, FRAME_CS(%rsp)")
			report(g > 0 && L[g + 1] == "jnz .Lcommon_dispatch" && L[g + 2] == "movq FRAME_RIP(%rsp), %rax", "the comparison runs only for an entry from the kernel code segment")
			# The dispatch the fault path rejoins is the one the ordinary entry runs, and is joined from one place only.
			g = find(".Lcommon_dispatch:")
			report(g > 0 && seq(g + 1, "movq %rsp, %rdi ; movq %rsp, %rbx ; andq $-16, %rsp ; call int_handler"), "the common dispatch saves the frame, aligns the stack and calls int_handler")
			j = 0
			for (i = 1; i <= n; i++) if (L[i] == "jmp .Lcommon_dispatch") j++
			report(j == 1, "only the fault path of a return to ring 3 jumps to the common dispatch")
		} else {
			# The two labels before the user-return IRETQs of the dispatch file.
			a = find("amd64_user_task_iretq:")
			report(a > 0 && L[a + 1] == "iretq" && L[prevI(a)] == "swapgs", "amd64_user_task_iretq labels the IRETQ after a SWAPGS")
			a = find("amd64_user_frame_iretq:")
			report(a > 0 && L[a + 1] == "iretq" && L[prevI(a)] == "swapgs", "amd64_user_frame_iretq labels the IRETQ after a SWAPGS")
		}
	}'
}

# Runs the analysis over the entry and the dispatch file.
out=$(asmcheck "$X/trap.S" trap.S; asmcheck "$X/dispatch.S" dispatch.S)
echo "$out"
if echo "$out" | grep -q '^FAIL'; then fail=1; fi
if [ "$(echo "$out" | grep -c '^ok')" -lt 24 ]; then bad 'the analysis ran to its end (too few checks reported)'; fi

# The gates of the vectors that arrive between the exchange and the return use the paranoid entry.
body() {
	awk -v m="$2" '$0 ~ "^\\.macro " m "( |$)" { f = 1; next } f && /^\.endm/ { exit } f { print }' "$1"
}
for m in ISR_NOERR ISR_ERR; do
	if body "$X/trap.S" $m | grep -qF 'jmp amd64_common_interrupt'; then ok "$m enters through the ordinary entry"; else bad "$m enters through the ordinary entry"; fi
done
for m in ISR_PARANOID_NOERR ISR_PARANOID_ERR; do
	if body "$X/trap.S" $m | grep -qF 'jmp amd64_paranoid_interrupt'; then ok "$m enters through the paranoid entry"; else bad "$m enters through the paranoid entry"; fi
done
for v in 2 18; do
	if grep -qE "^ISR_PARANOID_NOERR $v\$" "$X/trap.S"; then ok "vector $v uses a paranoid stub"; else bad "vector $v uses a paranoid stub"; fi
done
if grep -qE '^ISR_PARANOID_ERR 8$' "$X/trap.S"; then ok 'vector 8 uses a paranoid stub'; else bad 'vector 8 uses a paranoid stub'; fi
n=$(grep -cE '^ISR_PARANOID' "$X/trap.S")
if [ "$n" = 3 ]; then ok 'exactly three vectors use paranoid stubs'; else bad 'exactly three vectors use paranoid stubs'; fi
# The debug vector has an entry of its own, and the fault table names it.
if grep -qE '^ISR_(PARANOID_)?(NOERR|ERR) 1$' "$X/trap.S"; then bad 'vector 1 has no macro stub'; else ok 'vector 1 has no macro stub'; fi
has "$X/trap.S" '.quad .Lfault0, .Lfault1, .Lfault2, .Lfault3' 'the fault table names the debug entry as vector 1'
if norm "$X/trap.S" | grep -qE '^\.Lfault1:$'; then ok 'the debug entry is defined in the entry file'; else bad 'the debug entry is defined in the entry file'; fi
n=$(grep -cE '^ISR_(NOERR|ERR) ' "$X/trap.S")
if [ "$n" = 28 ]; then ok 'the other 28 exception vectors use the ordinary stubs'; else bad 'the other 28 exception vectors use the ordinary stubs'; fi
# The gates of every other vector, the table-driven ones, jump to the ordinary entry only.
n=$(grep -cE 'jmp amd64_paranoid_interrupt' "$X/trap.S")
if [ "$n" = 3 ]; then ok 'only the two paranoid macros and the debug entry jump to the paranoid entry'; else bad 'only the two paranoid macros and the debug entry jump to the paranoid entry'; fi
if grep -qE 'jmp amd64_common_interrupt$' "$X/trap.S"; then ok 'the other stubs jump to the ordinary entry'; else bad 'the other stubs jump to the ordinary entry'; fi

# The stacks: the double fault, NMI and machine check gates are on their own stacks.
has "$X/int.c" 'idt[8].ist = 1;' 'the double fault gate has IST1'
has "$X/int.c" 'idt[2].ist = 2;' 'the NMI gate has IST2'
has "$X/int.c" 'idt[18].ist = 3;' 'the machine check gate has IST3'
has "$X/int.c" 'idt[1].ist = 4;' 'the debug gate has IST4'
has "$X/descriptor.c" '#define AMD64_IST_COUNT 4U' 'there are four IST stacks'
has "$X/descriptor.c" 'state->tss.ist4 = ist_bottoms[cpu][3] + AMD64_STACK_SIZE;' 'the TSS names the top of the debug stack as IST4'

# A debug exception in ring 0 is dropped before the debug status is attributed to a task, and the
# points come back on the way out to ring 3.
if awk '
	/^handle_fault\(/ { f = 1 }
	f && /vector == INT_DEBUG && \(frame->cs & 3U\) == 0U/ { a = NR }
	f && /amd64_debug_kernel\(frame\);/ { b = NR }
	f && /amd64_debug_hit\(&point_address/ { c = NR; exit }
	END { exit !(a > 0 && b > a && c > b) }' "$X/int.c"; then
	ok 'handle_fault drops a ring 0 debug exception before it reads the status for a task'
else
	bad 'handle_fault drops a ring 0 debug exception before it reads the status for a task'
fi
if awk '
	/^int_handler\(/ { f = 1 }
	f && /frame->vector = INT_SYSCALL;/ { a = NR }
	f && /\(frame->cs & 3U\) == 3U\)/ && a > 0 { b = NR }
	f && /amd64_debug_user_return\(\);/ { c = NR; exit }
	END { exit !(a > 0 && b > a && c > b) }' "$X/int.c"; then
	ok 'int_handler turns the debug points back on at its end for a return to ring 3'
else
	bad 'int_handler turns the debug points back on at its end for a return to ring 3'
fi
# The ring 0 debug path runs on the debug stack: it calls no kernel callback and takes no lock.
if awk '/^amd64_debug_kernel\(/ { f = 1 } f { print } f && /^}/ { exit }' "$X/task.c" | grep -qE '(^|[^a-z_])kernel_[a-z_]+\(|hal_printf|hal_spin|hal_lock|hal_mutex|hal_cpu_irq'; then
	bad 'the ring 0 debug path calls no kernel callback and takes no lock'
else
	ok 'the ring 0 debug path calls no kernel callback and takes no lock'
fi

# The base the exchange brings in is zeroed on every CPU, after the kernel's base is set.
has "$X/defs.h" '#define AMD64_MSR_KERNEL_GS_BASE 0xc0000102U' 'the KERNEL_GS_BASE MSR number'
if awk '/asm_write_msr\(AMD64_MSR_GS_BASE,/ { a = NR } /asm_write_msr\(AMD64_MSR_KERNEL_GS_BASE, 0\);/ { b = NR } END { exit !(a > 0 && b > a) }' "$X/percpu.c"; then
	ok 'amd64_percpu_select zeroes KERNEL_GS_BASE after it sets GS_BASE'
else
	bad 'amd64_percpu_select zeroes KERNEL_GS_BASE after it sets GS_BASE'
fi
has "$X/percpu.c" 'amd64_gs_base_is_kernel((uint64_t)(uintptr_t)cpu)' 'a per-CPU state outside the upper half is refused'

# insns FILE: the code of one source file without its comments: the instructions and
# labels of an assembly file (norm), or the text of a C file with its comments removed
# (the instructions of its inline assembly are in its strings).
insns() {
	case "$1" in
	*.S) norm "$1" ;;
	*) awk '
		{
			line = $0
			out = ""
			while (1) {
				if (incomment) {
					i = index(line, "*/")
					if (i == 0) { line = ""; break }
					line = substr(line, i + 2)
					incomment = 0
					continue
				}
				i = index(line, "/*")
				j = index(line, "//")
				if (j > 0 && (i == 0 || j < i)) {
					out = out substr(line, 1, j - 1)
					line = ""
					break
				}
				if (i == 0) break
				out = out substr(line, 1, i - 1)
				line = substr(line, i + 2)
				incomment = 1
			}
			print out line
		}' "$1" ;;
	esac
}

# srcfiles: every source file of the x86_64 HAL, in a fixed order.
srcfiles() {
	find "$X" -type f \( -name '*.c' -o -name '*.h' -o -name '*.S' \) | sort
}

# A user program must never be able to write its own GS base.
fsgs=0
for f in $(srcfiles); do
	if insns "$f" | grep -qiE 'wrgsbase|rdgsbase|wrfsbase|rdfsbase'; then fsgs=1; fi
done
if [ "$fsgs" = 1 ]; then
	bad 'no FSGSBASE instruction is used'
else
	ok 'no FSGSBASE instruction is used'
fi

# Only amd64_percpu_select writes the GS base and the base the exchange brings in; the entry
# reads the first and nothing else names them.
msr=0
for f in $(srcfiles); do
	case "$f" in
	*/percpu.c | */defs.h | */trap.S) continue ;;
	esac
	if insns "$f" | grep -qE 'AMD64_MSR_(KERNEL_)?GS_BASE|0xc000010[12]'; then msr=1; fi
done
if [ "$msr" = 1 ]; then
	bad 'the GS base MSRs are named only in percpu.c, defs.h and the entry'
else
	ok 'the GS base MSRs are named only in percpu.c, defs.h and the entry'
fi
if norm "$X/trap.S" | grep -qE '^wrmsr$'; then
	bad 'the entry and return paths never write an MSR'
else
	ok 'the entry and return paths never write an MSR'
fi

# The kernel never loads GS with an instruction either (a segment load would replace the base).
gsload=0
for f in $(srcfiles); do
	if insns "$f" | grep -qE 'mov[a-z]*[[:space:]][^:]*,[[:space:]]*%gs([^:]|$)|(^|[^a-z])lgs[[:space:]]'; then gsload=1; fi
done
if [ "$gsload" = 1 ]; then
	bad 'no instruction of the kernel loads the GS selector'
else
	ok 'no instruction of the kernel loads the GS selector'
fi

# A signal handler and its stack are checked before the return frame is rewritten.
if awk '
	/^hal_task_signal_enter\(/ { f = 1 }
	f && /amd64_user_address_valid\(handler\)/ { a = NR }
	f && /amd64_user_address_valid\(stack_pointer\)/ { b = NR }
	f && /frame->rip = handler;/ { c = NR; exit }
	END { exit !(a > 0 && b > 0 && c > a && c > b) }' "$X/task.c"; then
	ok 'hal_task_signal_enter checks the handler and the stack before it rewrites the frame'
else
	bad 'hal_task_signal_enter checks the handler and the stack before it rewrites the frame'
fi

# The glue of the ring 0 debug path, read without its comments: fn FILE NAME prints one function.
cfunc() {
	insns "$1" | awk -v name="$2" '
		index($0, name "(") == 1 { f = 1 }
		f { print }
		f && /^}/ { exit }'
}

# A debug exception on the debug stack itself is refused before anything else is done.
if cfunc "$X/task.c" amd64_debug_kernel | awk '
	/amd64_debug_stack_nested\(/ { a = NR }
	a > 0 && /!= 0\)/ && !b { b = NR }
	b > 0 && /HAL_FATAL\(/ && !c { c = NR }
	/amd64_debug_kernel_decide\(/ { d = NR }
	END { exit !(a > 0 && b >= a && c > b && d > c) }'; then
	ok 'the ring 0 debug path refuses a nested exception before it decides'
else
	bad 'the ring 0 debug path refuses a nested exception before it decides'
fi

# A hit of a point turns the points off and records it, and a step is stopped.
if cfunc "$X/task.c" amd64_debug_kernel | awk '
	/if \(action\.disarm != 0\)/ { a = NR }
	a > 0 && /movq %0, %%dr7/ && !b { b = NR }
	b > 0 && /cpu->debug_disarmed = 1U;/ && !c { c = NR }
	c > 0 && /frame->rflags &= action\.rflags_keep;/ && !d { d = NR }
	END { exit !(a > 0 && b > a && c > b && d > c) }'; then
	ok 'the ring 0 debug path turns the points off on a hit and stops a step'
else
	bad 'the ring 0 debug path turns the points off on a hit and stops a step'
fi

# The points come back only for a processor that turned them off.
if cfunc "$X/task.c" amd64_debug_user_return | awk '
	/if \(cpu->debug_disarmed == 0U\)/ { a = NR }
	a > 0 && NR == a + 1 && /return;/ { b = NR }
	b > 0 && /cpu->debug_disarmed = 0U;/ && !c { c = NR }
	c > 0 && /movq %0, %%dr7/ && !d { d = NR }
	END { exit !(a > 0 && b > a && c > b && d > c) }'; then
	ok 'amd64_debug_user_return leaves a processor whose points were not turned off alone'
else
	bad 'amd64_debug_user_return leaves a processor whose points were not turned off alone'
fi

# Loading the points of a task clears the mark that they were turned off, after it disables them.
if cfunc "$X/task.c" amd64_debug_load | awk '
	/movq %0, %%dr7/ && !a { a = NR }
	a > 0 && /debug_disarmed = 0U;/ && !b { b = NR }
	END { exit !(a > 0 && b > a) }'; then
	ok 'amd64_debug_load clears the mark that the points were turned off'
else
	bad 'amd64_debug_load clears the mark that the points were turned off'
fi

if [ "$fail" = 0 ]; then echo PASS; else echo FAIL; fi
exit "$fail"
