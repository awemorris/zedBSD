/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reproduces the x86_64 hazard of a user program loading GS: the processor
 * replaces the GS base with the base of the descriptor (zero), and the
 * kernel must still find its own per-CPU state at every entry.  Each mode
 * loads GS and then makes the kernel run: the machine must neither fault
 * nor stop.  Run it under the QEMU or machine of the reproduction, one
 * mode per run, and read the kernel's state from the debugger when it
 * stops.
 *
 *   r1  load the user data selector (0x1b) and spin: the next timer
 *       interrupt enters the kernel on the user's GS base
 *   r2  load 0x1b, then call a system call by SYSCALL while the user stack
 *       pointer is a valid address of this program other than the stack
 *   r3  load the null selector and spin (Intel and QEMU TCG clear the base,
 *       AMD before Zen 3 keeps it)
 *   r4  load 0x1b and make a system call by SYSCALL in a loop with the
 *       normal stack, then print PASS
 *   r5  as r4 with the null selector
 *
 * Expected after the fix: r1 and r3 keep spinning and the kernel stays up
 * (stop them with a signal from another shell: the process is killed
 * normally); r2, r4 and r5 print PASS.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define USER_DATA_SELECTOR 0x1bU
#define LOOP_COUNT 100000

static void load_gs(uint16_t selector);
static long call_getpid(void);
static long call_getpid_on(void *stack);
static void spin(void);

/* A stack the system call of r2 is made on, 16 KiB with the pointer at its middle. */
static char alternate_stack[16384] __attribute__((aligned(16)));

int
main(
	int argc,
	char **argv)
{
	long first;
	long value;
	int index;

	/* Takes the mode. */
	if (argc != 2) {
		fprintf(stderr, "usage: gs-load r1|r2|r3|r4|r5\n");
		return 2;
	}

	/* Loads GS, then makes the kernel run, according to the mode. */
	if (strcmp(argv[1], "r1") == 0) {
		printf("r1: loading GS=0x1b and spinning\n");
		fflush(stdout);
		load_gs(USER_DATA_SELECTOR);
		spin();
	} else if (strcmp(argv[1], "r2") == 0) {
		first = getpid();
		load_gs(USER_DATA_SELECTOR);
		value = call_getpid_on(alternate_stack + sizeof(alternate_stack) / 2);
		printf("%s: r2 syscall on the alternate stack returned %ld (expected %ld)\n",
		    value == first ? "PASS" : "FAIL", value, first);
		return value == first ? 0 : 1;
	} else if (strcmp(argv[1], "r3") == 0) {
		printf("r3: loading GS=0 and spinning\n");
		fflush(stdout);
		load_gs(0);
		spin();
	} else if (strcmp(argv[1], "r4") == 0 || strcmp(argv[1], "r5") == 0) {
		first = getpid();
		load_gs(argv[1][1] == '4' ? USER_DATA_SELECTOR : 0);
		for (index = 0; index < LOOP_COUNT; index++) {
			value = call_getpid();
			if (value != first) {
				printf("FAIL: %s system call %d returned %ld (expected %ld)\n",
				    argv[1], index, value, first);
				return 1;
			}
		}
		printf("PASS: %s %d system calls after the GS load\n", argv[1], LOOP_COUNT);
		return 0;
	} else {
		fprintf(stderr, "gs-load: unknown mode %s\n", argv[1]);
		return 2;
	}

	/* Reaches only if the spin ended. */
	return 0;
}

/* Loads a selector into GS the way any ring 3 code may. */
static void
load_gs(
	uint16_t selector)
{
	/* The move to a segment register is allowed at ring 3 in 64-bit mode. */
	__asm__ volatile("movw %0, %%gs" : : "r"(selector) : "memory");
}

/* The getpid system call made with SYSCALL. */
static long
call_getpid(
	void)
{
	long number;

	/* rax holds the number; the kernel returns the result in rax, and SYSCALL spoils rcx and r11. */
	number = 35;
	__asm__ volatile("syscall"
	    : "+a"(number)
	    :
	    : "rcx", "r11", "memory");
	return number;
}

/* The same system call with another stack pointer, which the kernel must leave alone. */
static long
call_getpid_on(
	void *stack)
{
	long number;
	void *saved;

	/* Swaps the stack pointer around the instruction; no memory is touched while it is changed. */
	number = 35;
	__asm__ volatile(
	    "movq %%rsp, %1\n\t"
	    "movq %2, %%rsp\n\t"
	    "syscall\n\t"
	    "movq %1, %%rsp"
	    : "+a"(number), "=&r"(saved)
	    : "r"(stack)
	    : "rcx", "r11", "memory");
	return number;
}

/* Runs forever so that interrupts arrive while the user's GS base is in place. */
static void
spin(
	void)
{
	/* The loop has no system call: only interrupts enter the kernel. */
	for (;;)
		__asm__ volatile("pause");
}
