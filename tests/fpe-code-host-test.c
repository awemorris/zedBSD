/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/kern/fpe-code.c: the si_code of a SIGFPE follows the
 * exception the architecture reported, not a fixed integer-divide code.
 *
 * The expected values are written as numbers (the codes of POSIX <signal.h>:
 * FPE_INTDIV 1, FPE_INTOVF 2, FPE_FLTDIV 3, FPE_FLTOVF 4, FPE_FLTUND 5,
 * FPE_FLTRES 6, FPE_FLTINV 7, FPE_FLTSUB 8), so that a wrong constant in the
 * code under test cannot hide behind the same constant in the test.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/fpe-code-host-test.c src/kern/fpe-code.c \
 *     -o build/fpe-code-host-test && ./build/fpe-code-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <kern/fpe-code.h>

/* The x87 control word with every exception masked (the power-on value is 0x037f). */
#define X87_ALL_MASKED	0x037fU

/* The MXCSR with every exception masked (the power-on value is 0x1f80). */
#define MXCSR_ALL_MASKED	0x1f80U

/* How many checks failed. */
static int failures;

/* Forward declarations. */
static void expect_code(int got, int want, const char *what);
static uintptr_t x87_status(unsigned int control, unsigned int status);
static void test_x86_integer(void);
static void test_x86_x87(void);
static void test_x86_simd(void);
static void test_m68k(void);
static void test_mips(void);
static void test_armv7(void);
static void test_sparcv9(void);

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_x86_integer();
	test_x86_x87();
	test_x86_simd();
	test_m68k();
	test_mips();
	test_armv7();
	test_sparcv9();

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
expect_code(
	int got,
	int want,
	const char *what)
{
	/* Reports a code that differs from the expected one. */
	if (got != want) {
		printf("FAIL: %s: got %d, want %d\n", what, got, want);
		failures++;
	}
}

/*
 * Builds the status the HAL passes for an x87 error: the control word above the status word.
 */
static uintptr_t
x87_status(
	unsigned int control,
	unsigned int status)
{
	return ((uintptr_t)control << 16) | (uintptr_t)status;
}

/*
 * Checks the traps of x86 that are not floating-point.
 */
static void
test_x86_integer(void)
{
	/* The divide error is an integer division. */
	expect_code(fpe_code_x86(0, 0), 1, "x86 vector 0");

	/* The overflow trap is an integer overflow. */
	expect_code(fpe_code_x86(4, 0), 2, "x86 vector 4");

	/* A vector that is not arithmetic keeps the divide code. */
	expect_code(fpe_code_x86(13, 0), 1, "x86 vector 13");
}

/*
 * Checks the x87 error (vector 16) against the control and status words.
 */
static void
test_x86_x87(void)
{
	/* A zero divide with its exception unmasked. */
	expect_code(fpe_code_x86(16, x87_status(0x037bU, 0x0084U)), 3, "x87 divide by zero");

	/* Every exception masked reports the general code. */
	expect_code(fpe_code_x86(16, x87_status(X87_ALL_MASKED, 0x0004U)), 7, "x87 all masked");

	/* An invalid operation wins over a zero divide raised with it. */
	expect_code(fpe_code_x86(16, x87_status(0x0372U, 0x0005U)), 7, "x87 invalid before divide");

	/* A stack fault is an invalid operation. */
	expect_code(fpe_code_x86(16, x87_status(0x037eU, 0x0041U)), 7, "x87 stack fault");

	/* An overflow with its exception unmasked. */
	expect_code(fpe_code_x86(16, x87_status(0x0377U, 0x0028U)), 4, "x87 overflow");

	/* An underflow with its exception unmasked. */
	expect_code(fpe_code_x86(16, x87_status(0x036fU, 0x0030U)), 5, "x87 underflow");

	/* A denormal operand is reported as an underflow. */
	expect_code(fpe_code_x86(16, x87_status(0x037dU, 0x0002U)), 5, "x87 denormal");

	/* An inexact result with its exception unmasked. */
	expect_code(fpe_code_x86(16, x87_status(0x035fU, 0x0020U)), 6, "x87 inexact");

	/* No raised flag at all reports the general code. */
	expect_code(fpe_code_x86(16, x87_status(0x0300U, 0x0000U)), 7, "x87 no flag");
}

/*
 * Checks the SIMD error (vector 19) against MXCSR.
 */
static void
test_x86_simd(void)
{
	/* A zero divide with its exception unmasked. */
	expect_code(fpe_code_x86(19, 0x1d84U), 3, "simd divide by zero");

	/* Every exception masked reports the general code. */
	expect_code(fpe_code_x86(19, 0x1f84U), 7, "simd all masked");

	/* An invalid operation wins over a zero divide raised with it. */
	expect_code(fpe_code_x86(19, (MXCSR_ALL_MASKED & ~0x280U) | 0x05U), 7, "simd invalid before divide");

	/* An overflow with its exception unmasked. */
	expect_code(fpe_code_x86(19, (MXCSR_ALL_MASKED & ~0x400U) | 0x08U), 4, "simd overflow");

	/* An underflow with its exception unmasked. */
	expect_code(fpe_code_x86(19, (MXCSR_ALL_MASKED & ~0x800U) | 0x10U), 5, "simd underflow");

	/* A denormal operand is reported as an underflow. */
	expect_code(fpe_code_x86(19, (MXCSR_ALL_MASKED & ~0x100U) | 0x02U), 5, "simd denormal");

	/* An inexact result with its exception unmasked. */
	expect_code(fpe_code_x86(19, (MXCSR_ALL_MASKED & ~0x1000U) | 0x20U), 6, "simd inexact");

	/* A masked inexact flag beside an unmasked zero divide still reports the divide. */
	expect_code(fpe_code_x86(19, (MXCSR_ALL_MASKED & ~0x200U) | 0x24U), 3, "simd divide with masked inexact");
}

/*
 * Checks every M68K arithmetic vector.
 */
static void
test_m68k(void)
{
	/* The divide by zero exception. */
	expect_code(fpe_code_m68k(5), 1, "m68k 5");

	/* The CHK and CHK2 bounds check. */
	expect_code(fpe_code_m68k(6), 8, "m68k 6");

	/* TRAPcc, TRAPV and FTRAPcc. */
	expect_code(fpe_code_m68k(7), 2, "m68k 7");

	/* The branch or set on unordered condition. */
	expect_code(fpe_code_m68k(48), 7, "m68k 48");

	/* The inexact result. */
	expect_code(fpe_code_m68k(49), 6, "m68k 49");

	/* The floating-point divide by zero. */
	expect_code(fpe_code_m68k(50), 3, "m68k 50");

	/* The underflow. */
	expect_code(fpe_code_m68k(51), 5, "m68k 51");

	/* The operand error. */
	expect_code(fpe_code_m68k(52), 7, "m68k 52");

	/* The overflow. */
	expect_code(fpe_code_m68k(53), 4, "m68k 53");

	/* The signaling not-a-number. */
	expect_code(fpe_code_m68k(54), 7, "m68k 54");

	/* The unimplemented data type. */
	expect_code(fpe_code_m68k(55), 7, "m68k 55");

	/* A vector that is not arithmetic keeps the divide code. */
	expect_code(fpe_code_m68k(2), 1, "m68k 2");
}

/*
 * Checks the MIPS exception codes and the Cause field of the FCSR.
 */
static void
test_mips(void)
{
	/* An integer overflow. */
	expect_code(fpe_code_mips(12, 0), 2, "mips overflow");

	/* A zero divide (Cause bit Z is FCSR bit 15). */
	expect_code(fpe_code_mips(15, 1U << 15), 3, "mips divide by zero");

	/* An invalid operation wins over a zero divide raised with it (V is bit 16). */
	expect_code(fpe_code_mips(15, (1U << 16) | (1U << 15)), 7, "mips invalid before divide");

	/* An overflow (O is bit 14). */
	expect_code(fpe_code_mips(15, 1U << 14), 4, "mips float overflow");

	/* An underflow (U is bit 13). */
	expect_code(fpe_code_mips(15, 1U << 13), 5, "mips underflow");

	/* An inexact result (I is bit 12). */
	expect_code(fpe_code_mips(15, 1U << 12), 6, "mips inexact");

	/* An unimplemented operation (E is bit 17). */
	expect_code(fpe_code_mips(15, 1U << 17), 7, "mips unimplemented");

	/* No Cause bit at all reports the general code. */
	expect_code(fpe_code_mips(15, 0), 7, "mips no cause");

	/* The Flags field (bits 2 to 6) is not the Cause field. */
	expect_code(fpe_code_mips(15, 0x7cU), 7, "mips flags only");

	/* A code that is neither keeps the divide code. */
	expect_code(fpe_code_mips(8, 0), 1, "mips other");
}

/*
 * Checks the exception flags of the ARMv7 VFP.
 */
static void
test_armv7(void)
{
	/* No flag reports the general code. */
	expect_code(fpe_code_armv7(0), 7, "armv7 none");

	/* An invalid operation. */
	expect_code(fpe_code_armv7(0x01U), 7, "armv7 invalid");

	/* A zero divide. */
	expect_code(fpe_code_armv7(0x02U), 3, "armv7 divide by zero");

	/* An overflow. */
	expect_code(fpe_code_armv7(0x04U), 4, "armv7 overflow");

	/* An underflow. */
	expect_code(fpe_code_armv7(0x08U), 5, "armv7 underflow");

	/* An inexact result. */
	expect_code(fpe_code_armv7(0x10U), 6, "armv7 inexact");

	/* A denormal input. */
	expect_code(fpe_code_armv7(0x80U), 5, "armv7 denormal");

	/* The high bits of the register do not hide the flag. */
	expect_code(fpe_code_armv7(0xa0000002U), 3, "armv7 high bits");
}

/*
 * Checks the SPARC V9 trap type.
 */
static void
test_sparcv9(void)
{
	/* The integer division by zero. */
	expect_code(fpe_code_sparcv9(0x28), 1, "sparcv9 division");

	/* No trap type is needed. */
	expect_code(fpe_code_sparcv9(0), 1, "sparcv9 zero");
}
