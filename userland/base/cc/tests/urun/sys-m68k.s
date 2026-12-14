| zedBSD
| Copyright (C) 2026 Awe Morris
|
| SPDX-License-Identifier: Zlib

| The start of a test program and its two system calls, for the m68k test programs that
| urun.c's runtime serves.  The m68k Linux kernel starts a program with a stack
| that holds argc, then the argv pointers, a null, then the envp pointers.  This is a test
| tool only; it is not part of any program of the tree.  It is written for our own
| assembler (a comment starts with a bar, a number is plain decimal).
|
| Values referenced: the Linux m68k system call convention, from Linux man-pages 6.20
| syscall(2): the instruction is "trap #0", the number goes in d0, the return value comes
| back in d0, the arguments go in d1, d2, d3, d4, d5 and a0.  The numbers, from
| arch/m68k/kernel/syscalls/syscall.tbl: exit 1, write 4, exit_group 247.
| The C calling convention of our compiler: every argument is on the stack, the first at
| 4(%sp) at the entry; d2-d7 and a2-a6 are kept by the callee; the result is in d0.

	.text
	.even

| The process's entry.  Passes argc, argv and envp to main as C arguments, and ends the
| process with main's result.
	.globl _start
	.type _start,@function
_start:
	move.l %sp,%a2			| a2 keeps the initial stack pointer
	move.l (%a2),%d2		| d2 = argc
	lea 4(%a2),%a3			| a3 = argv
	lea 4(%a3,%d2.l*4),%a4		| a4 = envp, after the null that ends argv
	move.l %a4,-(%sp)
	move.l %a3,-(%sp)
	move.l %d2,-(%sp)
	jsr main
	lea 12(%sp),%sp
	move.l %d0,-(%sp)
	jsr __urun_exit
1:	bra.s 1b			| __urun_exit does not return
	.size _start,.-_start

| long __urun_write(int descriptor, const void *buffer, unsigned long count)
| Writes count bytes to the descriptor and returns what the system call returned.
	.globl __urun_write
	.type __urun_write,@function
__urun_write:
	movem.l %d2-%d3,-(%sp)		| d2 and d3 are the caller's
	move.l 12(%sp),%d1		| descriptor (4 for the return address, 8 for the two saved registers)
	move.l 16(%sp),%d2		| buffer
	move.l 20(%sp),%d3		| count
	moveq #4,%d0			| write
	trap #0
	movem.l (%sp)+,%d2-%d3
	rts
	.size __urun_write,.-__urun_write

| void __urun_exit(int status)
| Ends the process and does not return.
	.globl __urun_exit
	.type __urun_exit,@function
__urun_exit:
	move.l 4(%sp),%d1		| status
	move.l #247,%d0			| exit_group (more than moveq's 127)
	trap #0
	illegal				| the system call does not return
	.size __urun_exit,.-__urun_exit

| void *__m68k_read_tp(void)
| Reports the calling thread's thread pointer in a0 and in d0.  The compiled thread-local access
| sequences of our compiler and of GCC read it from a0 (jsr __m68k_read_tp, then x@TLSLE added to a0),
| while a C caller of a function that returns a pointer reads d0, so both hold the value.  A C function
| cannot return a pointer in a0, so this entry passes the start of the program's headers to the C function
| __urun_tls_pointer (urun.c), which builds the block of thread-local storage on the first call and returns
| the thread pointer, and then copies d0 into a0.  Only d0, d1, a0 and a1 are changed, which an ordinary
| call may destroy.  __ehdr_start is the address the linker gives the start of the ELF header.
	.globl __m68k_read_tp
	.type __m68k_read_tp,@function
__m68k_read_tp:
	move.l #__ehdr_start,-(%sp)	| the argument: the start of the program's headers
	jsr __urun_tls_pointer
	addq.l #4,%sp
	move.l %d0,%a0			| a0 = d0 = the thread pointer
	rts
	.size __m68k_read_tp,.-__m68k_read_tp
