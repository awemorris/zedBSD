/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the x87 pointer clearing: on AMD and Hygon processors without XSaveErPtr,
 * FXRSTOR and XRSTOR keep the previous context's x87 pointers (FIP, FDP,
 * FOP) unless FNINIT runs first.  src/hal/x86_64/xstate.c decides from CPUID
 * whether that is so, and amd64_xstate_restore() runs FNINIT before the
 * restore instruction when it is.
 *
 * Two kinds of case:
 *  - the decision, from fixtures of CPUID values with expectations worked
 *    out by hand from the vendor strings and CPUID.80000008H:EBX bit 2;
 *  - the instruction order of amd64_xstate_restore(), observed by running it
 *    with the trap flag set and recording which of FNINIT, FXRSTOR64 and
 *    XRSTOR64 the processor executes, in order.  On this (Intel) host
 *    FXRSTOR always loads the pointers, so the effect of FNINIT cannot be
 *    seen in the registers; the order of the instructions is what the
 *    kernel controls.
 *
 * Build and run (x86_64 Linux host):
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude -Isrc/hal/x86_64 \
 *     tests/amd64-xstate-fxleak-host-test.c -o build/amd64-xstate-fxleak-host-test && \
 *     ./build/amd64-xstate-fxleak-host-test
 *
 * With -DFXLEAK_BASELINE the test runs against a xstate.c that has not got the
 * fix (no decision, no flag): only the instruction order cases run, and they
 * fail there.  tests/amd64-xstate-fxleak-host-test-mutations.sh uses it and
 * mutates the source.
 */

#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>

/* Declarations of the kernel pieces that xstate.c calls; the host supplies them below. */
void *kernel_alloc(size_t size);
void kernel_free(void *p);

#ifdef FXLEAK_BASELINE
/*
 * The flag the source under test lacks.
 *
 * The test defines it so the instruction order cases link; nothing reads it.
 */
static int xstate_fx_pointer_leak;
#endif

#include "../src/hal/x86_64/xstate-policy.c"

/*
 * The source under test; the mutation script points this at a changed copy.
 */
#ifndef XSTATE_SOURCE
#define XSTATE_SOURCE "../src/hal/x86_64/xstate.c"
#endif
#include XSTATE_SOURCE

/* The CPUID vendor strings, written out so the fixtures do not use the code's macros. */
#define AMD_EBX 0x68747541U	/* "Auth" */
#define AMD_EDX 0x69746e65U	/* "enti" */
#define AMD_ECX 0x444d4163U	/* "cAMD" */
#define HYGON_EBX 0x6f677948U	/* "Hygo" */
#define HYGON_EDX 0x6e65476eU	/* "nGen" */
#define HYGON_ECX 0x656e6975U	/* "uine" */
#define INTEL_EBX 0x756e6547U	/* "Genu" */
#define INTEL_EDX 0x49656e69U	/* "ineI" */
#define INTEL_ECX 0x6c65746eU	/* "ntel" */

/* The instructions the order test tells apart. */
#define OP_FNINIT 'N'
#define OP_FXRSTOR 'F'
#define OP_XRSTOR 'X'

/* How many instructions one trace holds, and how far into the function it looks. */
#define TRACE_MAX 64
#define TRACE_LIMIT_BYTES 1024

/* The trap flag in EFLAGS. */
#define TF_BIT 0x100U

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

/*
 * The instructions the trap handler saw amd64_xstate_restore() execute, as
 * OP_* letters in order.
 *
 * The handler fills it while the trap flag is on and run_restore() reads it
 * afterwards.
 */
static char trace[TRACE_MAX];

/* How many letters of trace are filled. */
static unsigned trace_length;

/* Nonzero while the trap handler should record; zero makes it switch the trap flag off. */
static volatile int stepping;

/* The address of amd64_xstate_restore(), the start of the range the handler records. */
static uintptr_t function_begin;

static void expect(int condition, const char *what);
#ifndef FXLEAK_BASELINE
static void test_decision(void);
static void expect_decision(const char *what, uint32_t eb, uint32_t ed, uint32_t ec, uint32_t max_ext, uint32_t ext8, int want);
static void test_detect_on_this_host(void);
#endif
static void on_trap(int signo, siginfo_t *info, void *context);
static void run_restore(int mode, int leak, const char *want, const char *what);
static void test_order(void);

/*
 * Allocates memory for the code under test.
 */
void *
kernel_alloc(
	size_t size)
{
	/* Succeeded: the host allocator answers for the kernel's. */
	return malloc(size);
}

/*
 * Frees memory the code under test allocated.
 */
void
kernel_free(
	void *p)
{
	/* Hands the memory back to the host allocator. */
	free(p);
}

/*
 * Fills memory for the code under test.
 */
void *
hal_memset(
	void *s,
	int c,
	size_t n)
{
	void *result;

	/* Fills the bytes with the host library. */
	result = memset(s, c, n);

	/* Succeeded: the filled memory. */
	return result;
}

/*
 * Copies memory for the code under test.
 */
void *
hal_memcpy(
	void *d,
	const void *s,
	size_t n)
{
	void *result;

	/* Copies the bytes with the host library. */
	result = memcpy(d, s, n);

	/* Succeeded: the destination. */
	return result;
}

/*
 * Swallows a diagnostic line from the code under test.
 */
void
amd64_hal_debugf(
	const char *format,
	...)
{
	(void)format;
}

/*
 * Swallows a log line from the code under test.
 */
int
hal_printf(
	const char *format,
	...)
{
	(void)format;

	/* Succeeded: nothing was printed. */
	return 0;
}

/*
 * Runs every case and reports whether all passed.
 */
int
main(
	void)
{
#ifndef FXLEAK_BASELINE
	/* Checks the decision from CPUID values and from this host's CPU. */
	test_decision();
	test_detect_on_this_host();
#endif

	/* Checks the order of the restore instructions. */
	test_order();

	/* Reports the outcome. */
	printf("amd64-xstate-fxleak-host-test: %d checks, %d failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/*
 * Records one check and prints the failed ones.
 */
static void
expect(
	int condition,
	const char *what)
{
	/* Counts the check. */
	checks++;

	/* Names the failed check. */
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

#ifndef FXLEAK_BASELINE
/*
 * Checks the decision for one set of vendor and extended-leaf values.
 */
static void
expect_decision(
	const char *what,
	uint32_t eb,
	uint32_t ed,
	uint32_t ec,
	uint32_t max_ext,
	uint32_t ext8,
	int want)
{
	char label[160];
	int got;

	/* Asks the code under test for its decision. */
	got = fx_pointer_leak_decide(eb, ed, ec, max_ext, ext8);

	/* Compares it with the hand-worked answer. */
	snprintf(label, sizeof(label), "decision %s: got %d want %d", what, got, want);
	expect(got == want, label);
}

/*
 * Checks the decision on fixtures: the leak exists on AMD and Hygon without
 * XSaveErPtr, nowhere else.
 */
static void
test_decision(void)
{
	/* Intel never leaks, with or without the leaf or the bit. */
	expect_decision("intel, leaf, no bit", INTEL_EBX, INTEL_EDX, INTEL_ECX, 0x80000008U, 0U, 0);
	expect_decision("intel, leaf, bit", INTEL_EBX, INTEL_EDX, INTEL_ECX, 0x80000008U, 4U, 0);
	expect_decision("intel, no leaf", INTEL_EBX, INTEL_EDX, INTEL_ECX, 0x80000004U, 0U, 0);

	/* AMD before XSaveErPtr (Zen 1 and older): leaf present, bit 2 clear. */
	expect_decision("amd, leaf, bit 2 clear", AMD_EBX, AMD_EDX, AMD_ECX, 0x8000001fU, 0U, 1);
	expect_decision("amd, leaf, other bits only", AMD_EBX, AMD_EDX, AMD_ECX, 0x80000008U, 0xfffffffbU, 1);
	expect_decision("amd, leaf 8 exactly, bit 2 clear", AMD_EBX, AMD_EDX, AMD_ECX, 0x80000008U, 0x00000200U, 1);

	/* AMD with XSaveErPtr (Zen 2 and newer): the pointers are always saved. */
	expect_decision("amd, bit 2 set", AMD_EBX, AMD_EDX, AMD_ECX, 0x80000021U, 4U, 0);
	expect_decision("amd, bit 2 set with others", AMD_EBX, AMD_EDX, AMD_ECX, 0x80000008U, 0xffffffffU, 0);

	/* AMD without leaf 80000008H: no bit to read, so the leak stays. */
	expect_decision("amd, max leaf 80000007", AMD_EBX, AMD_EDX, AMD_ECX, 0x80000007U, 4U, 1);
	expect_decision("amd, max leaf 80000000", AMD_EBX, AMD_EDX, AMD_ECX, 0x80000000U, 0U, 1);
	expect_decision("amd, max leaf 0", AMD_EBX, AMD_EDX, AMD_ECX, 0U, 0U, 1);

	/* Hygon derives from Zen 1 and follows the same rule. */
	expect_decision("hygon, bit 2 clear", HYGON_EBX, HYGON_EDX, HYGON_ECX, 0x8000001fU, 0U, 1);
	expect_decision("hygon, bit 2 set", HYGON_EBX, HYGON_EDX, HYGON_ECX, 0x8000001fU, 4U, 0);
	expect_decision("hygon, no leaf", HYGON_EBX, HYGON_EDX, HYGON_ECX, 0x80000001U, 0U, 1);

	/* Each word of the vendor string counts: one wrong word is another vendor. */
	expect_decision("amd with intel ebx", INTEL_EBX, AMD_EDX, AMD_ECX, 0x80000008U, 0U, 0);
	expect_decision("amd with intel edx", AMD_EBX, INTEL_EDX, AMD_ECX, 0x80000008U, 0U, 0);
	expect_decision("amd with intel ecx", AMD_EBX, AMD_EDX, INTEL_ECX, 0x80000008U, 0U, 0);
	expect_decision("hygon with amd ecx still hygon edx", HYGON_EBX, HYGON_EDX, AMD_ECX, 0x80000008U, 0U, 0);
	expect_decision("hygon with intel ebx", INTEL_EBX, HYGON_EDX, HYGON_ECX, 0x80000008U, 0U, 0);
	expect_decision("all zero vendor", 0U, 0U, 0U, 0x80000008U, 0U, 0);
}

/*
 * Checks the real CPUID of this host: an Intel host must decide no leak.
 */
static void
test_detect_on_this_host(void)
{
	char line[256];
	char vendor[64];
	char *text;
	FILE *f;
	int got;
	int found;
	int parsed;
	int same_intel;
	int same_amd;
	int same_hygon;

	/* Starts without a vendor name. */
	vendor[0] = '\0';

	/* Opens the host's CPU description. */
	f = fopen("/proc/cpuinfo", "r");
	if (f == NULL) {
		printf("SKIP: detect on this host (no /proc/cpuinfo)\n");
		return;
	}

	/* Reads lines until the vendor line has been parsed. */
	found = 0;
	while (!found) {
		text = fgets(line, sizeof(line), f);
		if (text == NULL)
			break;

		/* Takes the vendor name from the line when it is the vendor line. */
		parsed = sscanf(line, "vendor_id : %63s", vendor);
		if (parsed == 1)
			found = 1;
	}

	/* Closes the host's CPU description. */
	fclose(f);

	/* Asks the code under test what it decides on this processor. */
	got = detect_fx_pointer_leak();
	printf("host vendor %s: detect_fx_pointer_leak() = %d\n", vendor, got);

	/* Compares the vendor name with the three the decision knows. */
	same_intel = strcmp(vendor, "GenuineIntel");
	same_amd = strcmp(vendor, "AuthenticAMD");
	same_hygon = strcmp(vendor, "HygonGenuine");

	/* An Intel host must decide no leak; an AMD host may decide either. */
	if (same_intel == 0)
		expect(got == 0, "detect on an Intel host is 0");
	else if (same_amd == 0 || same_hygon == 0)
		expect(got == 0 || got == 1, "detect on an AMD host is 0 or 1");
}

#endif

/*
 * Records the restore instructions as they are about to run.
 *
 * The trap flag makes the processor call this before each instruction
 * once the test has set it.
 */
static void
on_trap(
	int signo,
	siginfo_t *info,
	void *context)
{
	ucontext_t *uc;
	const uint8_t *code;
	uintptr_t rip;
	unsigned length;
	unsigned reg;

	/* Ignores the signal number and information, which the handler does not need. */
	(void)signo;
	(void)info;

	/* Reads the address of the instruction about to run. */
	uc = context;
	rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];

	/* Switches the trap flag off once the test has stopped stepping. */
	if (!stepping) {
		uc->uc_mcontext.gregs[REG_EFL] &= ~(greg_t)TF_BIT;
		return;
	}

	/* Keeps the trap flag on for the next instruction. */
	uc->uc_mcontext.gregs[REG_EFL] |= (greg_t)TF_BIT;

	/* Ignores instructions outside the function under test. */
	if (rip < function_begin || rip >= function_begin + TRACE_LIMIT_BYTES)
		return;

	/* Looks at the bytes of the instruction. */
	code = (const uint8_t *)rip;
	length = 0;

	/* FNINIT is DB E3. */
	if (code[0] == 0xdb && code[1] == 0xe3) {
		if (trace_length < TRACE_MAX)
			trace[trace_length++] = OP_FNINIT;

		/* FNINIT is not a restore, so nothing more to look at. */
		return;
	}

	/* Skips a REX prefix before the two-byte opcode. */
	if (code[0] >= 0x40 && code[0] <= 0x4f)
		length = 1;

	/* FXRSTOR64 is 0F AE /1 and XRSTOR64 is 0F AE /5. */
	if (code[length] == 0x0f && code[length + 1] == 0xae) {
		reg = (code[length + 2] >> 3) & 7U;

		/* Records FXRSTOR64 when the extension field is 1. */
		if (reg == 1 && trace_length < TRACE_MAX)
			trace[trace_length++] = OP_FXRSTOR;

		/* Records XRSTOR64 when the extension field is 5. */
		if (reg == 5 && trace_length < TRACE_MAX)
			trace[trace_length++] = OP_XRSTOR;
	}
}

/*
 * Runs amd64_xstate_restore() once under the trap flag and compares the order.
 */
static void
run_restore(
	int mode,
	int leak,
	const char *want,
	const char *what)
{
	static uint8_t area[4096] __attribute__((aligned(64)));
	char label[200];
	struct sigaction action;
	struct sigaction old;
	int difference;
	int matches;
	unsigned end;

	/* Makes a valid area for either instruction: what XSAVE writes. */
	memset(area, 0, sizeof(area));
	__asm__ volatile("fxsave64 (%0)" : : "r"(area) : "memory");
	if (mode == AMD64_XSTATE_MODE_XSAVE) {
		__asm__ volatile("xsave64 (%0)" : : "r"(area), "a"(3U), "d"(0U) : "memory");
		boot_layout.xcr0 = 3U;
	}

	/* Sets the mode and the flag the restore reads. */
	boot_layout.mode = (enum amd64_xstate_mode)mode;
	xstate_fx_pointer_leak = leak;

	/* Installs the trap handler. */
	memset(&action, 0, sizeof(action));
	action.sa_sigaction = on_trap;
	action.sa_flags = SA_SIGINFO;
	sigemptyset(&action.sa_mask);
	sigaction(SIGTRAP, &action, &old);

	/* Runs the restore with the trap flag on, then switches it off. */
	trace_length = 0;
	function_begin = (uintptr_t)amd64_xstate_restore;
	stepping = 1;
	__asm__ volatile("pushfq; orq $0x100,(%%rsp); popfq" : : : "memory", "cc");
	amd64_xstate_restore(area);
	stepping = 0;
	__asm__ volatile("pushfq; andq $-257,(%%rsp); popfq" : : : "memory", "cc");

	/* Puts the previous handler back. */
	sigaction(SIGTRAP, &old, NULL);

	/* Keeps room for the terminator when the trace filled the buffer. */
	end = trace_length;
	if (end >= TRACE_MAX)
		end = TRACE_MAX - 1;

	/* Ends the string at the last letter. */
	trace[end] = '\0';

	/* A trace that filled the buffer cannot match; otherwise it must equal the wanted order. */
	matches = 0;
	difference = strcmp(trace, want);
	if (trace_length < TRACE_MAX && difference == 0)
		matches = 1;

	/* Compares the recorded order with the wanted one. */
	snprintf(label, sizeof(label), "order %s: got \"%s\" want \"%s\"", what, trace, want);
	expect(matches, label);
}

/*
 * Checks that FNINIT comes first, before the restore, exactly when the flag is set.
 */
static void
test_order(void)
{
	/* Each mode and flag value gives its own order. */
	run_restore(AMD64_XSTATE_MODE_FXSAVE, 1, "NF", "fxsave mode, leak");
	run_restore(AMD64_XSTATE_MODE_FXSAVE, 0, "F", "fxsave mode, no leak");
	run_restore(AMD64_XSTATE_MODE_XSAVE, 1, "NX", "xsave mode, leak");
	run_restore(AMD64_XSTATE_MODE_XSAVE, 0, "X", "xsave mode, no leak");

	/* Called again, the answer does not change (no state kept between calls). */
	run_restore(AMD64_XSTATE_MODE_FXSAVE, 1, "NF", "fxsave mode, leak, again");
}
