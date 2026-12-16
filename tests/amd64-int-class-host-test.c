/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86_64/int-class.c: which owner the amd64 kernel
 * gives to each interrupt vector.  The NMI (vector 2) is its own class from
 * ring 3 and from ring 0 alike: it is never an exception that is delivered
 * to the interrupted process, and it never runs the user-return work.  The
 * other vectors keep the owners the dispatcher always gave them.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/amd64-int-class-host-test.c -o build/amd64-int-class-host-test && \
 *     ./build/amd64-int-class-host-test
 *
 * The expected values are the vector assignments of src/hal/x86_64/defs.h
 * (IRQ 0x40 to 0x7f, MSI 0xd0 to 0xdf, notify 0xf0, TLB 0xf1, error 0xfe,
 * spurious 0xff, system call 0xc2 and the 0xc3 marker) and the architectural
 * rule that vectors 0 to 31 are exceptions (the NMI, vector 2, and the machine check,
 * vector 18, being classes of their own), written out by hand below.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../src/hal/x86_64/int-class.c"

/* The code segments of the kernel and of user mode (RPL 3), as the CPU pushes them. */
#define CS_KERNEL 0x08U
#define CS_USER   0x23U

static void expect(int condition, const char *what);
static void expect_class(int vector, uint64_t cs, enum amd64_int_class want, const char *what);
static void test_nmi(void);
static void test_mce(void);
static void test_exceptions(void);
static void test_irq_range(void);
static void test_msi_range(void);
static void test_local_apic_vectors(void);
static void test_syscall(void);
static void test_undefined(void);
static void test_returns_to_user(void);
static void test_entry_swaps_gs(void);
static void test_gs_base_is_kernel(void);

/* How many checks failed. */
static int failures;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_nmi();
	test_mce();
	test_exceptions();
	test_irq_range();
	test_msi_range();
	test_local_apic_vectors();
	test_syscall();
	test_undefined();
	test_returns_to_user();
	test_entry_swaps_gs();
	test_gs_base_is_kernel();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("FAIL: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/*
 * Records one failed check without stopping the run.
 */
static void
expect(
	int condition,
	const char *what)
{
	/* Names the failed check so a run shows every failure. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * Checks the class of one vector.
 */
static void
expect_class(
	int vector,
	uint64_t cs,
	enum amd64_int_class want,
	const char *what)
{
	enum amd64_int_class got;

	/* Classifies and compares. */
	got = amd64_int_classify(vector, cs);
	expect(got == want, what);
}

/*
 * Vector 2 is the NMI from either ring.
 */
static void
test_nmi(void)
{
	/* From ring 3 it is not an exception delivered to the process. */
	expect_class(2, CS_USER, AMD64_INT_CLASS_NMI, "NMI from ring 3");

	/* From ring 0 it is the same class. */
	expect_class(2, CS_KERNEL, AMD64_INT_CLASS_NMI, "NMI from ring 0");

	/* The other privilege levels (which no kernel segment uses) make no difference. */
	expect_class(2, 0x01U, AMD64_INT_CLASS_NMI, "NMI with RPL 1");
	expect_class(2, 0x02U, AMD64_INT_CLASS_NMI, "NMI with RPL 2");
}

/*
 * Vector 18 is the machine check from either ring: never a fault
 * handed to a process.
 */
static void
test_mce(void)
{
	/* From ring 3 it is not an exception delivered to the process. */
	expect_class(18, CS_USER, AMD64_INT_CLASS_MCE, "machine check from ring 3");

	/* From ring 0 it is the same class. */
	expect_class(18, CS_KERNEL, AMD64_INT_CLASS_MCE, "machine check from ring 0");

	/* Its neighbours are still faults. */
	expect_class(17, CS_USER, AMD64_INT_CLASS_FAULT, "alignment check is a fault");
	expect_class(19, CS_USER, AMD64_INT_CLASS_FAULT, "SIMD exception is a fault");

	/* It never runs the user-return work, even from ring 3. */
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_MCE, CS_USER) == 0,
	    "machine check from ring 3 has no user-return work");
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_MCE, CS_KERNEL) == 0,
	    "machine check from ring 0 has no user-return work");
}

/*
 * The other vectors below 32 are exceptions from either ring.
 */
static void
test_exceptions(void)
{
	int vector;
	enum amd64_int_class from_user;
	enum amd64_int_class from_kernel;

	/* Walks 0 to 31 except the NMI and the machine check. */
	for (vector = 0; vector < 32; vector++) {
		if (vector == 2 || vector == 18)
			continue;
		from_user = amd64_int_classify(vector, CS_USER);
		from_kernel = amd64_int_classify(vector, CS_KERNEL);
		if (from_user != AMD64_INT_CLASS_FAULT || from_kernel != AMD64_INT_CLASS_FAULT) {
			expect(0, "every other vector below 32 is a fault");
			return;
		}
	}
	expect(1, "every other vector below 32 is a fault");

	/* The page fault and breakpoint by name. */
	expect_class(14, CS_USER, AMD64_INT_CLASS_FAULT, "page fault");
	expect_class(3, CS_USER, AMD64_INT_CLASS_FAULT, "breakpoint");
	expect_class(0, CS_KERNEL, AMD64_INT_CLASS_FAULT, "divide error");
	expect_class(31, CS_KERNEL, AMD64_INT_CLASS_FAULT, "last exception vector");
	expect_class(32, CS_KERNEL, AMD64_INT_CLASS_UNDEFINED, "vector 32 is not an exception");
}

/*
 * The I/O APIC vectors are 0x40 to 0x40 + 63 = 0x7f.
 */
static void
test_irq_range(void)
{
	/* The edges inside. */
	expect_class(0x40, CS_USER, AMD64_INT_CLASS_IRQ, "first IRQ vector");
	expect_class(0x7f, CS_USER, AMD64_INT_CLASS_IRQ, "last IRQ vector");
	expect_class(0x60, CS_KERNEL, AMD64_INT_CLASS_IRQ, "IRQ vector from ring 0");

	/* The edges outside. */
	expect_class(0x3f, CS_USER, AMD64_INT_CLASS_UNDEFINED, "vector below the IRQ range");
	expect_class(0x80, CS_USER, AMD64_INT_CLASS_UNDEFINED, "vector above the IRQ range");
}

/*
 * The message-signaled vectors are 0xd0 to 0xdf.
 */
static void
test_msi_range(void)
{
	/* The edges inside. */
	expect_class(0xd0, CS_USER, AMD64_INT_CLASS_MSI, "first MSI vector");
	expect_class(0xdf, CS_USER, AMD64_INT_CLASS_MSI, "last MSI vector");

	/* The edges outside. */
	expect_class(0xcf, CS_USER, AMD64_INT_CLASS_UNDEFINED, "vector below the MSI range");
	expect_class(0xe0, CS_USER, AMD64_INT_CLASS_UNDEFINED, "vector above the MSI range");
}

/*
 * The locally generated APIC vectors.
 */
static void
test_local_apic_vectors(void)
{
	/* Each has its own class, from either ring. */
	expect_class(0xf0, CS_USER, AMD64_INT_CLASS_NOTIFY, "notify vector");
	expect_class(0xf1, CS_USER, AMD64_INT_CLASS_TLB, "TLB vector");
	expect_class(0xfe, CS_USER, AMD64_INT_CLASS_ERROR, "error vector");
	expect_class(0xff, CS_USER, AMD64_INT_CLASS_SPURIOUS, "spurious vector");
	expect_class(0xf0, CS_KERNEL, AMD64_INT_CLASS_NOTIFY, "notify vector from ring 0");
	expect_class(0xff, CS_KERNEL, AMD64_INT_CLASS_SPURIOUS, "spurious vector from ring 0");

	/* The vectors between are not taken. */
	expect_class(0xf2, CS_USER, AMD64_INT_CLASS_UNDEFINED, "vector after TLB");
	expect_class(0xfd, CS_USER, AMD64_INT_CLASS_UNDEFINED, "vector before error");
}

/*
 * System calls count only from ring 3.
 */
static void
test_syscall(void)
{
	/* The software-interrupt and fast-entry markers from ring 3. */
	expect_class(0xc2, CS_USER, AMD64_INT_CLASS_SYSCALL, "int syscall from ring 3");
	expect_class(0xc3, CS_USER, AMD64_INT_CLASS_SYSCALL, "fast syscall marker from ring 3");

	/* From ring 0 nothing owns them. */
	expect_class(0xc2, CS_KERNEL, AMD64_INT_CLASS_UNDEFINED, "int syscall from ring 0");
	expect_class(0xc3, CS_KERNEL, AMD64_INT_CLASS_UNDEFINED, "fast syscall marker from ring 0");

	/* A privilege level of 1 or 2 is not ring 3: only both low bits set mean user. */
	expect_class(0xc2, 0x09U, AMD64_INT_CLASS_UNDEFINED, "int syscall with RPL 1");
	expect_class(0xc2, 0x0aU, AMD64_INT_CLASS_UNDEFINED, "int syscall with RPL 2");
}

/*
 * Values that are no vector at all.
 */
static void
test_undefined(void)
{
	/* The marker of an undefined entry (0xffffffff as an int) and other junk. */
	expect_class(-1, CS_USER, AMD64_INT_CLASS_UNDEFINED, "negative vector");
	expect_class(256, CS_USER, AMD64_INT_CLASS_UNDEFINED, "vector 256");
	expect_class(0x7fffffff, CS_KERNEL, AMD64_INT_CLASS_UNDEFINED, "huge vector");
	expect_class(0x20, CS_USER, AMD64_INT_CLASS_UNDEFINED, "first vector after the exceptions");
	expect_class(0xc4, CS_USER, AMD64_INT_CLASS_UNDEFINED, "vector after the fast syscall marker");
}

/*
 * Only the asynchronous classes from ring 3 run the user-return work.
 */
static void
test_returns_to_user(void)
{
	/* Each asynchronous class from ring 3. */
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_IRQ, CS_USER) == 1, "IRQ from ring 3 returns to user");
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_MSI, CS_USER) == 1, "MSI from ring 3 returns to user");
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_NOTIFY, CS_USER) == 1, "notify from ring 3 returns to user");
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_TLB, CS_USER) == 1, "TLB from ring 3 returns to user");
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_ERROR, CS_USER) == 1, "error from ring 3 returns to user");
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_SPURIOUS, CS_USER) == 1, "spurious from ring 3 returns to user");

	/* The same classes from ring 0 do not. */
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_IRQ, CS_KERNEL) == 0, "IRQ from ring 0 stays in the kernel");
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_NOTIFY, CS_KERNEL) == 0, "notify from ring 0 stays in the kernel");

	/* The NMI never does, even from ring 3. */
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_NMI, CS_USER) == 0, "NMI from ring 3 has no user-return work");
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_NMI, CS_KERNEL) == 0, "NMI from ring 0 has no user-return work");

	/* Exceptions, system calls and undefined vectors handle their own return. */
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_FAULT, CS_USER) == 0, "fault is not an asynchronous return");
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_SYSCALL, CS_USER) == 0, "syscall is not an asynchronous return");
	expect(amd64_int_returns_to_user(AMD64_INT_CLASS_UNDEFINED, CS_USER) == 0, "undefined is not an asynchronous return");
}

/*
 * An ordinary entry exchanges the GS base exactly when the privilege level of
 * its code segment is nonzero (a copy of the assembly test).
 */
static void
test_entry_swaps_gs(void)
{
	uint64_t cs;

	/* The user code segment (the descriptor and the RPL 3 forms) swaps. */
	expect(amd64_entry_swaps_gs(CS_USER) == 1, "an entry from ring 3 swaps GS");
	expect(amd64_entry_swaps_gs(0x1bU) == 1, "the user data selector's RPL swaps GS");
	expect(amd64_entry_swaps_gs(0x03U) == 1, "any selector with RPL 3 swaps GS");

	/* The kernel code segment does not. */
	expect(amd64_entry_swaps_gs(CS_KERNEL) == 0, "an entry from ring 0 does not swap GS");
	expect(amd64_entry_swaps_gs(0x10U) == 0, "the kernel data selector does not swap GS");

	/* Only the two low bits decide, as in the test of the entry: any nonzero RPL swaps. */
	expect(amd64_entry_swaps_gs(0x09U) == 1, "RPL 1 swaps GS, as the entry's testb $3 does");
	expect(amd64_entry_swaps_gs(0x0aU) == 1, "RPL 2 swaps GS, as the entry's testb $3 does");

	/* The bits above the privilege level do not matter. */
	cs = 0xffffffffffff0000ULL;
	expect(amd64_entry_swaps_gs(cs | 3U) == 1, "high bits do not stop a swap");
	expect(amd64_entry_swaps_gs(cs) == 0, "high bits do not cause a swap");
}

/*
 * A GS base is the kernel's exactly when its sign bit is set.
 */
static void
test_gs_base_is_kernel(void)
{
	/* The per-CPU states are in the kernel image, in the upper half. */
	expect(amd64_gs_base_is_kernel(AMD64_IMAGE_BASE) == 1, "the image base is a kernel GS base");
	expect(amd64_gs_base_is_kernel(AMD64_IMAGE_BASE + 0x123456U) == 1, "an address in the image is a kernel GS base");
	expect(amd64_gs_base_is_kernel(AMD64_DIRECT_BASE) == 1, "the direct map is the upper half too");
	expect(amd64_gs_base_is_kernel(~(uint64_t)0) == 1, "the highest address is a kernel GS base");
	expect(amd64_gs_base_is_kernel(0x8000000000000000ULL) == 1, "the lowest upper-half value is a kernel GS base");

	/* What a user program can load is zero, or anything in the lower half. */
	expect(amd64_gs_base_is_kernel(0) == 0, "zero is the user's GS base");
	expect(amd64_gs_base_is_kernel(0x10U) == 0, "a small address is the user's");
	expect(amd64_gs_base_is_kernel(0x00007fffffffffffULL) == 0, "the top of the user half is the user's");
	expect(amd64_gs_base_is_kernel(0x7fffffffffffffffULL) == 0, "the highest positive value is the user's");
}
