/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for BUG-784: on AMD and Hygon processors without XSaveErPtr,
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

/* The pieces of the kernel that xstate.c calls, as host stubs. */
void *kernel_alloc(size_t size);
void kernel_free(void *p);
void *
kernel_alloc(size_t size)
{
	return malloc(size);
}
void
kernel_free(void *p)
{
	free(p);
}
void *
hal_memset(void *s, int c, size_t n)
{
	return memset(s, c, n);
}
void *
hal_memcpy(void *d, const void *s, size_t n)
{
	return memcpy(d, s, n);
}
int
hal_printf(const char *format, ...)
{
	(void)format;
	return 0;
}

#ifdef FXLEAK_BASELINE
/* The source under test has no flag: this one is never read. */
static int xstate_fx_pointer_leak;
#endif

#include "../src/hal/x86_64/xstate-policy.c"
/* The source under test; the mutation script points this at a changed copy. */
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
#define TRACE_MAX 64
#define TRACE_LIMIT_BYTES 1024
#define TF_BIT 0x100U

static int failures;
static int checks;

static char trace[TRACE_MAX];
static unsigned trace_length;
static volatile int stepping;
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

static void
expect(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

#ifndef FXLEAK_BASELINE
static void
expect_decision(const char *what, uint32_t eb, uint32_t ed, uint32_t ec, uint32_t max_ext, uint32_t ext8, int want)
{
	char label[160];
	int got;

	got = fx_pointer_leak_decide(eb, ed, ec, max_ext, ext8);
	snprintf(label, sizeof(label), "decision %s: got %d want %d", what, got, want);
	expect(got == want, label);
}

/* Fixtures: the leak exists on AMD and Hygon without XSaveErPtr, nowhere else. */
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

/* The real CPUID of this host: Intel here must decide no leak. */
static void
test_detect_on_this_host(void)
{
	char line[256];
	char vendor[64];
	FILE *f;
	int got;

	vendor[0] = '\0';
	f = fopen("/proc/cpuinfo", "r");
	if (f == NULL) {
		printf("SKIP: detect on this host (no /proc/cpuinfo)\n");
		return;
	}
	while (fgets(line, sizeof(line), f) != NULL) {
		if (sscanf(line, "vendor_id : %63s", vendor) == 1)
			break;
	}
	fclose(f);
	got = detect_fx_pointer_leak();
	printf("host vendor %s: detect_fx_pointer_leak() = %d\n", vendor, got);
	if (strcmp(vendor, "GenuineIntel") == 0)
		expect(got == 0, "detect on an Intel host is 0");
	else if (strcmp(vendor, "AuthenticAMD") == 0 || strcmp(vendor, "HygonGenuine") == 0)
		expect(got == 0 || got == 1, "detect on an AMD host is 0 or 1");
}

#endif

/* The trap handler: records the restore instructions as they are about to run. */
static void
on_trap(int signo, siginfo_t *info, void *context)
{
	ucontext_t *uc;
	const uint8_t *code;
	uintptr_t rip;
	unsigned length;

	(void)signo;
	(void)info;
	uc = context;
	rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
	if (!stepping) {
		uc->uc_mcontext.gregs[REG_EFL] &= ~(greg_t)TF_BIT;
		return;
	}

	/* Keeps the trap flag on for the next instruction. */
	uc->uc_mcontext.gregs[REG_EFL] |= (greg_t)TF_BIT;
	if (rip < function_begin || rip >= function_begin + TRACE_LIMIT_BYTES)
		return;
	code = (const uint8_t *)rip;
	length = 0;
	if (code[0] == 0xdb && code[1] == 0xe3) {
		if (trace_length < TRACE_MAX)
			trace[trace_length++] = OP_FNINIT;
		return;
	}
	if (code[0] >= 0x40 && code[0] <= 0x4f)
		length = 1;
	if (code[length] == 0x0f && code[length + 1] == 0xae) {
		unsigned reg;

		reg = (code[length + 2] >> 3) & 7U;
		if (reg == 1 && trace_length < TRACE_MAX)
			trace[trace_length++] = OP_FXRSTOR;
		if (reg == 5 && trace_length < TRACE_MAX)
			trace[trace_length++] = OP_XRSTOR;
	}
}

/* Runs amd64_xstate_restore() once under the trap flag and compares the order. */
static void
run_restore(int mode, int leak, const char *want, const char *what)
{
	static uint8_t area[4096] __attribute__((aligned(64)));
	char label[200];
	struct sigaction action;
	struct sigaction old;

	/* Makes a valid area for either instruction: what XSAVE writes. */
	memset(area, 0, sizeof(area));
	__asm__ volatile("fxsave64 (%0)" : : "r"(area) : "memory");
	if (mode == AMD64_XSTATE_MODE_XSAVE) {
		__asm__ volatile("xsave64 (%0)" : : "r"(area), "a"(3U), "d"(0U) : "memory");
		boot_layout.xcr0 = 3U;
	}
	boot_layout.mode = (enum amd64_xstate_mode)mode;
	xstate_fx_pointer_leak = leak;

	memset(&action, 0, sizeof(action));
	action.sa_sigaction = on_trap;
	action.sa_flags = SA_SIGINFO;
	sigemptyset(&action.sa_mask);
	sigaction(SIGTRAP, &action, &old);

	trace_length = 0;
	function_begin = (uintptr_t)amd64_xstate_restore;
	stepping = 1;
	__asm__ volatile("pushfq; orq $0x100,(%%rsp); popfq" : : : "memory", "cc");
	amd64_xstate_restore(area);
	stepping = 0;
	__asm__ volatile("pushfq; andq $-257,(%%rsp); popfq" : : : "memory", "cc");

	sigaction(SIGTRAP, &old, NULL);
	trace[trace_length < TRACE_MAX ? trace_length : TRACE_MAX - 1] = '\0';
	snprintf(label, sizeof(label), "order %s: got \"%s\" want \"%s\"", what, trace, want);
	expect(trace_length < TRACE_MAX && strcmp(trace, want) == 0, label);
}

/* FNINIT comes first, before the restore, exactly when the flag is set. */
static void
test_order(void)
{
	run_restore(AMD64_XSTATE_MODE_FXSAVE, 1, "NF", "fxsave mode, leak");
	run_restore(AMD64_XSTATE_MODE_FXSAVE, 0, "F", "fxsave mode, no leak");
	run_restore(AMD64_XSTATE_MODE_XSAVE, 1, "NX", "xsave mode, leak");
	run_restore(AMD64_XSTATE_MODE_XSAVE, 0, "X", "xsave mode, no leak");
	/* Called again, the answer does not change (no state kept between calls). */
	run_restore(AMD64_XSTATE_MODE_FXSAVE, 1, "NF", "fxsave mode, leak, again");
}

int
main(void)
{
#ifndef FXLEAK_BASELINE
	test_decision();
	test_detect_on_this_host();
#endif
	test_order();
	printf("amd64-xstate-fxleak-host-test: %d checks, %d failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
