/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the encoding translations in src/libc/fenv-map.h for the three
 * hardware floating-point units.
 *
 * The expected numbers are written out from the architecture manuals, not
 * taken from the translation code:
 *
 *	x87 and SSE status: IE 0x01, DE 0x02, ZE 0x04, OE 0x08, UE 0x10, PE 0x20
 *	x87 status only:    SF 0x40
 *	RC (x87 and MXCSR): 0 nearest, 1 down, 2 up, 3 toward zero
 *	AArch64 FPCR RMode: 0 nearest, 1 up, 2 down, 3 toward zero
 *	RISC-V fflags:      NX 0x01, UF 0x02, OF 0x04, DZ 0x08, NV 0x10
 *	RISC-V frm:         0 nearest, 1 toward zero, 2 down, 3 up, 4 ties to max
 *
 * The abstract values are FE_INVALID 0x01, FE_DIVBYZERO 0x02, FE_OVERFLOW
 * 0x04, FE_UNDERFLOW 0x08, FE_INEXACT 0x10 and the directions 0 nearest,
 * 1 toward zero, 2 down, 3 up.
 *
 * The last line is `libc-fenv-map-host-test: PASS` or `FAIL`.
 */

#include <stdio.h>

#include "include/libc/fenv.h"
#include "src/libc/fenv-map.h"

#if defined(__has_include)
#if __has_include("src/libc/fpformat.h")
#include "src/libc/fpformat.h"
#define FENV_MAP_TEST_HAS_FPFORMAT 1
#endif
#endif

static int checks;
static int failed;

/* Records one check of an unsigned value. */
static void
check_unsigned(
	unsigned int actual,
	unsigned int expected,
	const char *what)
{
	checks++;
	if (actual != expected) {
		failed++;
		printf("FAIL: %s: got 0x%x, want 0x%x\n", what, actual, expected);
	}
}

/* Records one check of a signed value. */
static void
check_int(
	int actual,
	int expected,
	const char *what)
{
	checks++;
	if (actual != expected) {
		failed++;
		printf("FAIL: %s: got %d, want %d\n", what, actual, expected);
	}
}

/* Checks the x86 translations. */
static void
test_x86(void)
{
	unsigned int flags;
	unsigned int hardware;
	unsigned int rc;
	int direction;

	/* Each abstract flag lands on its own status bit. */
	check_unsigned(fenv_map_x86_flags_to_hw(0x01U), 0x01U, "x86 invalid");
	check_unsigned(fenv_map_x86_flags_to_hw(0x02U), 0x04U, "x86 divbyzero");
	check_unsigned(fenv_map_x86_flags_to_hw(0x04U), 0x08U, "x86 overflow");
	check_unsigned(fenv_map_x86_flags_to_hw(0x08U), 0x10U, "x86 underflow");
	check_unsigned(fenv_map_x86_flags_to_hw(0x10U), 0x20U, "x86 inexact");

	/* All 32 abstract values survive the round trip and never reach DE or SF. */
	for (flags = 0U; flags < 32U; flags++) {
		hardware = fenv_map_x86_flags_to_hw(flags);
		check_unsigned(fenv_map_x86_flags_from_hw(hardware), flags, "x86 flags round trip");
		check_unsigned(hardware & 0xc2U, 0U, "x86 flags avoid DE and SF");
	}

	/* The denormal and stack-fault bits mean nothing to the abstract flags. */
	check_unsigned(fenv_map_x86_flags_from_hw(0x02U), 0U, "x86 DE ignored");
	check_unsigned(fenv_map_x86_flags_from_hw(0x40U), 0U, "x86 SF ignored");
	check_unsigned(fenv_map_x86_flags_from_hw(0xffc2U), 0U, "x86 other bits ignored");
	check_unsigned(fenv_map_x86_flags_from_hw(0x3fU), 0x1fU, "x86 all six flags");

	/* MXCSR bits above the flags do not leak into the flags. */
	check_unsigned(fenv_map_x86_flags_from_hw(0x1f80U), 0U, "x86 MXCSR masks ignored");

	/* The direction table and its inverse. */
	check_unsigned(fenv_map_x86_round_to_hw(0), 0U, "x86 nearest rc");
	check_unsigned(fenv_map_x86_round_to_hw(1), 3U, "x86 toward zero rc");
	check_unsigned(fenv_map_x86_round_to_hw(2), 1U, "x86 down rc");
	check_unsigned(fenv_map_x86_round_to_hw(3), 2U, "x86 up rc");
	for (direction = 0; direction < 4; direction++) {
		rc = fenv_map_x86_round_to_hw(direction);
		check_int(fenv_map_x86_round_from_hw(rc), direction, "x86 direction round trip");
	}

	/* FLT_ROUNDS: 0 toward zero, 1 nearest, 2 up, 3 down. */
	check_int(fenv_map_x86_flt_rounds(0U), 1, "x86 FLT_ROUNDS nearest");
	check_int(fenv_map_x86_flt_rounds(1U), 3, "x86 FLT_ROUNDS down");
	check_int(fenv_map_x86_flt_rounds(2U), 2, "x86 FLT_ROUNDS up");
	check_int(fenv_map_x86_flt_rounds(3U), 0, "x86 FLT_ROUNDS toward zero");

	/* An environment is refused when it has a bit the CPU cannot take or lacks x87 FCW bit 6. */
	check_int(fenv_map_x86_env_valid(0x037fU, 0x3fU, 0x1f80U, 0xffbfU), 1, "x86 valid env");
	check_int(fenv_map_x86_env_valid(0x0040U, 0x00U, 0x1f80U, 0xffbfU), 1, "x86 minimal FCW bit 6");
	check_int(fenv_map_x86_env_valid(0x0000U, 0x00U, 0x0000U, 0xffbfU), 0, "x86 zero env");
	check_int(fenv_map_x86_env_valid(0x033fU, 0x00U, 0x1f80U, 0xffbfU), 0, "x86 FCW bit 6 clear");
	check_int(fenv_map_x86_env_valid(0x037fU, 0x40U, 0x1f80U, 0xffbfU), 0, "x86 SF in status word");
	check_int(fenv_map_x86_env_valid(0x037fU, 0x100U, 0x1f80U, 0xffbfU), 0, "x86 condition code in status word");
	check_int(fenv_map_x86_env_valid(0x037fU, 0x00U, 0x10000U, 0xffbfU), 0, "x86 MXCSR bit 16");
	check_int(fenv_map_x86_env_valid(0x037fU, 0x00U, 0x1fc0U, 0xffbfU), 0, "x86 DAZ without DAZ support");
	check_int(fenv_map_x86_env_valid(0x037fU, 0x00U, 0x1fc0U, 0xffffU), 1, "x86 DAZ with DAZ support");
}

/* Checks the AArch64 translations. */
static void
test_arm64(void)
{
	unsigned int flags;
	unsigned int rmode;
	int direction;

	/* The five flags already have the abstract order. */
	for (flags = 0U; flags < 32U; flags++) {
		check_unsigned(fenv_map_arm64_flags_to_hw(flags), flags, "arm64 flags to hardware");
		check_unsigned(fenv_map_arm64_flags_from_hw(flags), flags, "arm64 flags from hardware");
	}
	check_unsigned(fenv_map_arm64_flags_from_hw(0x0800009fU), 0x1fU, "arm64 QC and IDC ignored");

	/* The direction table and its inverse. */
	check_unsigned(fenv_map_arm64_round_to_hw(0), 0U, "arm64 nearest");
	check_unsigned(fenv_map_arm64_round_to_hw(1), 3U, "arm64 toward zero");
	check_unsigned(fenv_map_arm64_round_to_hw(2), 2U, "arm64 down");
	check_unsigned(fenv_map_arm64_round_to_hw(3), 1U, "arm64 up");
	for (direction = 0; direction < 4; direction++) {
		rmode = fenv_map_arm64_round_to_hw(direction);
		check_int(fenv_map_arm64_round_from_hw(rmode), direction, "arm64 direction round trip");
	}

	/* FLT_ROUNDS. */
	check_int(fenv_map_arm64_flt_rounds(0U), 1, "arm64 FLT_ROUNDS nearest");
	check_int(fenv_map_arm64_flt_rounds(1U), 2, "arm64 FLT_ROUNDS up");
	check_int(fenv_map_arm64_flt_rounds(2U), 3, "arm64 FLT_ROUNDS down");
	check_int(fenv_map_arm64_flt_rounds(3U), 0, "arm64 FLT_ROUNDS toward zero");

	/* An environment keeps to the bits it owns and never enables a trap. */
	check_int(fenv_map_arm64_env_valid(0U, 0U), 1, "arm64 zero env");
	check_int(fenv_map_arm64_env_valid(0x07c80000U, 0x0800009fU), 1, "arm64 full env");
	check_int(fenv_map_arm64_env_valid(0x00800000U, 0x1fU), 1, "arm64 round and flags");
	check_int(fenv_map_arm64_env_valid(0x00000100U, 0U), 0, "arm64 trap enable IOE");
	check_int(fenv_map_arm64_env_valid(0x00009f00U, 0U), 0, "arm64 trap enables");
	check_int(fenv_map_arm64_env_valid(0x80000000U, 0U), 0, "arm64 FPCR bit 31");
	check_int(fenv_map_arm64_env_valid(0U, 0x20U), 0, "arm64 FPSR bit 5");
	check_int(fenv_map_arm64_env_valid(0U, 0x80000000U), 0, "arm64 FPSR bit 31");
}

/* Checks the RISC-V translations. */
static void
test_riscv(void)
{
	unsigned int flags;
	unsigned int frm;
	int direction;

	/* The five flags run in the reverse order of the abstract ones. */
	check_unsigned(fenv_map_riscv_flags_to_hw(0x01U), 0x10U, "riscv invalid");
	check_unsigned(fenv_map_riscv_flags_to_hw(0x02U), 0x08U, "riscv divbyzero");
	check_unsigned(fenv_map_riscv_flags_to_hw(0x04U), 0x04U, "riscv overflow");
	check_unsigned(fenv_map_riscv_flags_to_hw(0x08U), 0x02U, "riscv underflow");
	check_unsigned(fenv_map_riscv_flags_to_hw(0x10U), 0x01U, "riscv inexact");
	for (flags = 0U; flags < 32U; flags++) {
		check_unsigned(fenv_map_riscv_flags_from_hw(fenv_map_riscv_flags_to_hw(flags)),
			       flags, "riscv flags round trip");
	}

	/* The direction numbers match, and ties-to-max has no abstract name. */
	for (direction = 0; direction < 4; direction++) {
		frm = fenv_map_riscv_round_to_hw(direction);
		check_unsigned(frm, (unsigned int)direction, "riscv direction to hardware");
		check_int(fenv_map_riscv_round_from_hw(frm), direction, "riscv direction from hardware");
	}
	check_int(fenv_map_riscv_round_from_hw(4U), -1, "riscv RMM has no direction");
	check_int(fenv_map_riscv_round_from_hw(5U), -1, "riscv reserved 5");
	check_int(fenv_map_riscv_round_from_hw(7U), -1, "riscv dynamic 7");

	/* FLT_ROUNDS. */
	check_int(fenv_map_riscv_flt_rounds(0U), 1, "riscv FLT_ROUNDS nearest");
	check_int(fenv_map_riscv_flt_rounds(1U), 0, "riscv FLT_ROUNDS toward zero");
	check_int(fenv_map_riscv_flt_rounds(2U), 3, "riscv FLT_ROUNDS down");
	check_int(fenv_map_riscv_flt_rounds(3U), 2, "riscv FLT_ROUNDS up");
	check_int(fenv_map_riscv_flt_rounds(4U), 4, "riscv FLT_ROUNDS RMM");
	check_int(fenv_map_riscv_flt_rounds(5U), -1, "riscv FLT_ROUNDS reserved 5");
	check_int(fenv_map_riscv_flt_rounds(6U), -1, "riscv FLT_ROUNDS reserved 6");
	check_int(fenv_map_riscv_flt_rounds(7U), -1, "riscv FLT_ROUNDS dynamic");

	/* A reserved rounding field would fault the next floating-point operation. */
	check_int(fenv_map_riscv_env_valid(0x00U, 0U), 1, "riscv zero env");
	check_int(fenv_map_riscv_env_valid(0x1fU, 0U), 1, "riscv flags");
	check_int(fenv_map_riscv_env_valid((4U << 5) | 0x1fU, 0U), 1, "riscv RMM env");
	check_int(fenv_map_riscv_env_valid(5U << 5, 0U), 0, "riscv reserved 5 env");
	check_int(fenv_map_riscv_env_valid(6U << 5, 0U), 0, "riscv reserved 6 env");
	check_int(fenv_map_riscv_env_valid(7U << 5, 0U), 0, "riscv dynamic env");
	check_int(fenv_map_riscv_env_valid(0x100U, 0U), 0, "riscv bit 8");
	check_int(fenv_map_riscv_env_valid(0U, 1U), 0, "riscv reserved word");
}

/* Checks that the public numbers are the ones this test and the decimal conversion code assume. */
static void
test_public_values(void)
{
	check_int(FE_INVALID, 0x01, "FE_INVALID");
	check_int(FE_DIVBYZERO, 0x02, "FE_DIVBYZERO");
	check_int(FE_OVERFLOW, 0x04, "FE_OVERFLOW");
	check_int(FE_UNDERFLOW, 0x08, "FE_UNDERFLOW");
	check_int(FE_INEXACT, 0x10, "FE_INEXACT");
	check_int(FE_ALL_EXCEPT, 0x1f, "FE_ALL_EXCEPT");
	check_int(FE_TONEAREST, 0, "FE_TONEAREST");
	check_int(FE_TOWARDZERO, 1, "FE_TOWARDZERO");
	check_int(FE_DOWNWARD, 2, "FE_DOWNWARD");
	check_int(FE_UPWARD, 3, "FE_UPWARD");
	check_int((int)sizeof(fenv_t), 8, "sizeof(fenv_t)");

#ifdef FENV_MAP_TEST_HAS_FPFORMAT
	/* The decimal conversion code reads the direction through the same numbers. */
	check_int(FE_TONEAREST, ZFP_ROUND_NEAREST, "FE_TONEAREST is ZFP_ROUND_NEAREST");
	check_int(FE_TOWARDZERO, ZFP_ROUND_TOWARDZERO, "FE_TOWARDZERO is ZFP_ROUND_TOWARDZERO");
	check_int(FE_DOWNWARD, ZFP_ROUND_DOWNWARD, "FE_DOWNWARD is ZFP_ROUND_DOWNWARD");
	check_int(FE_UPWARD, ZFP_ROUND_UPWARD, "FE_UPWARD is ZFP_ROUND_UPWARD");
#endif
}

int
main(void)
{
	test_x86();
	test_arm64();
	test_riscv();
	test_public_values();

	printf("checks: %d, failures: %d\n", checks, failed);
	printf("libc-fenv-map-host-test: %s\n", failed == 0 ? "PASS" : "FAIL");

	return failed == 0 ? 0 : 1;
}
