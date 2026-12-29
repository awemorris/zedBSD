/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_FENV_MAP_H
#define LIBC_FENV_MAP_H

/*
 * Translations between the exception flags and rounding directions that
 * <fenv.h> exposes and the encodings the three hardware floating-point units
 * use.
 *
 * Nothing here touches a register, so the tables can be tried on any host.
 * The abstract exception flags are FE_INVALID 0x01, FE_DIVBYZERO 0x02,
 * FE_OVERFLOW 0x04, FE_UNDERFLOW 0x08 and FE_INEXACT 0x10.  The abstract
 * rounding directions are 0 to nearest, 1 toward zero, 2 downward and 3
 * upward.
 */

/* The mask of the FPCR bits an environment may carry: AHP, DN, FZ, RMode, FZ16. */
#define FENV_MAP_ARM64_FPCR_MASK 0x07C80000U

/* The mask of the FPSR bits an environment may carry: QC, IDC and the five flags. */
#define FENV_MAP_ARM64_FPSR_MASK 0x0800009FU

/*
 * The MXCSR bits a CPU accepts when it reports no mask of its own, which is
 * every bit except the denormals-are-zero bit.
 */
#define FENV_MAP_X86_MXCSR_MASK_DEFAULT 0xFFBFU

/*
 * Converts the abstract exception flags to the x87 and SSE status bits.
 *
 * The two units share the bit order of invalid, denormal, divide by zero,
 * overflow, underflow and inexact, so the abstract flags above the first one
 * move up past the denormal bit.
 */
static __inline unsigned int
fenv_map_x86_flags_to_hw(
	unsigned int flags)
{
	unsigned int hardware;

	/* Invalid stays in bit 0, and the other four skip the denormal bit. */
	hardware = flags & 0x01U;
	hardware |= (flags & 0x1eU) << 1;

	return hardware;
}

/*
 * Converts x87 or SSE status bits to the abstract exception flags.
 *
 * The denormal bit (0x02) and the x87 stack-fault bit (0x40) have no
 * counterpart and are dropped.
 */
static __inline unsigned int
fenv_map_x86_flags_from_hw(
	unsigned int hardware)
{
	unsigned int flags;

	/* Invalid stays in bit 0, and the other four move back over the denormal bit. */
	flags = hardware & 0x01U;
	flags |= (hardware >> 1) & 0x1eU;

	return flags;
}

/*
 * Converts an abstract rounding direction to the two-bit RC field of the x87
 * control word and of MXCSR.
 */
static __inline unsigned int
fenv_map_x86_round_to_hw(
	int direction)
{
	/* RC is 0 to nearest, 1 down, 2 up and 3 toward zero. */
	if (direction == 1)
		return 3U;
	if (direction == 2)
		return 1U;
	if (direction == 3)
		return 2U;

	return 0U;
}

/*
 * Converts the RC field of the x87 control word to the abstract rounding
 * direction.
 */
static __inline int
fenv_map_x86_round_from_hw(
	unsigned int rc)
{
	if (rc == 1U)
		return 2;
	if (rc == 2U)
		return 3;
	if (rc == 3U)
		return 1;

	return 0;
}

/*
 * Converts the RC field of the x87 control word to the value FLT_ROUNDS has
 * in that direction: 0 toward zero, 1 to nearest, 2 upward, 3 downward.
 */
static __inline int
fenv_map_x86_flt_rounds(
	unsigned int rc)
{
	if (rc == 1U)
		return 3;
	if (rc == 2U)
		return 2;
	if (rc == 3U)
		return 0;

	return 1;
}

/*
 * Reports whether an x86 environment may be loaded into the hardware.
 *
 * The x87 control word always reads back with bit 6 set even after loading
 * zero, so every environment captured by fegetenv has bit 6 set while a
 * zero-filled fenv_t is refused instead of unmasking every x87 trap.  A
 * status word carries only the six flag bits, and a MXCSR may not set a bit
 * the CPU does not implement, because loading one raises a general protection
 * fault.
 */
static __inline int
fenv_map_x86_env_valid(
	unsigned int control_word,
	unsigned int status_word,
	unsigned int mxcsr,
	unsigned int mxcsr_mask)
{
	/* Refuses a control word that could not have been read from the x87 unit. */
	if ((control_word & 0x40U) == 0U)
		return 0;

	/* Refuses a status word with bits above the six flags. */
	if ((status_word & ~0x3fU) != 0U)
		return 0;

	/* Refuses a MXCSR with a bit the CPU reserves. */
	if ((mxcsr & ~mxcsr_mask) != 0U)
		return 0;

	return 1;
}

/*
 * Converts the abstract exception flags to FPSR bits.  The AArch64 flags
 * already have the abstract order.
 */
static __inline unsigned int
fenv_map_arm64_flags_to_hw(
	unsigned int flags)
{
	return flags & 0x1fU;
}

/* Converts FPSR bits to the abstract exception flags. */
static __inline unsigned int
fenv_map_arm64_flags_from_hw(
	unsigned int hardware)
{
	return hardware & 0x1fU;
}

/*
 * Converts an abstract rounding direction to the RMode field of FPCR:
 * 0 to nearest, 1 upward, 2 downward and 3 toward zero.
 */
static __inline unsigned int
fenv_map_arm64_round_to_hw(
	int direction)
{
	if (direction == 1)
		return 3U;
	if (direction == 2)
		return 2U;
	if (direction == 3)
		return 1U;

	return 0U;
}

/* Converts the RMode field of FPCR to the abstract rounding direction. */
static __inline int
fenv_map_arm64_round_from_hw(
	unsigned int rmode)
{
	if (rmode == 1U)
		return 3;
	if (rmode == 2U)
		return 2;
	if (rmode == 3U)
		return 1;

	return 0;
}

/* Converts the RMode field of FPCR to the value FLT_ROUNDS has in that direction. */
static __inline int
fenv_map_arm64_flt_rounds(
	unsigned int rmode)
{
	if (rmode == 1U)
		return 2;
	if (rmode == 2U)
		return 3;
	if (rmode == 3U)
		return 0;

	return 1;
}

/*
 * Reports whether an AArch64 environment may be loaded into the hardware.
 *
 * Only the bits the environment owns are accepted.  The trap-enable bits are
 * refused, because this library has no way to enable a trap.
 */
static __inline int
fenv_map_arm64_env_valid(
	unsigned int fpcr,
	unsigned int fpsr)
{
	/* Refuses a FPCR outside the bits an environment owns. */
	if ((fpcr & ~FENV_MAP_ARM64_FPCR_MASK) != 0U)
		return 0;

	/* Refuses a FPSR outside the bits an environment owns. */
	if ((fpsr & ~FENV_MAP_ARM64_FPSR_MASK) != 0U)
		return 0;

	return 1;
}

/*
 * Converts the abstract exception flags to the fflags bits.  RISC-V orders
 * the five flags inexact first and invalid last, the reverse of the abstract
 * order.
 */
static __inline unsigned int
fenv_map_riscv_flags_to_hw(
	unsigned int flags)
{
	unsigned int hardware;

	/* Mirrors the five flag bits around the overflow bit. */
	hardware = (flags & 0x01U) << 4;
	hardware |= (flags & 0x02U) << 2;
	hardware |= flags & 0x04U;
	hardware |= (flags & 0x08U) >> 2;
	hardware |= (flags & 0x10U) >> 4;

	return hardware;
}

/* Converts the fflags bits to the abstract exception flags. */
static __inline unsigned int
fenv_map_riscv_flags_from_hw(
	unsigned int hardware)
{
	unsigned int flags;

	/* Mirrors the five flag bits around the overflow bit. */
	flags = (hardware & 0x01U) << 4;
	flags |= (hardware & 0x02U) << 2;
	flags |= hardware & 0x04U;
	flags |= (hardware & 0x08U) >> 2;
	flags |= (hardware & 0x10U) >> 4;

	return flags;
}

/*
 * Converts an abstract rounding direction to the frm field: 0 to nearest,
 * 1 toward zero, 2 downward and 3 upward, the same numbers.
 */
static __inline unsigned int
fenv_map_riscv_round_to_hw(
	int direction)
{
	return (unsigned int)direction & 3U;
}

/*
 * Converts the frm field to the abstract rounding direction.
 *
 * The round-to-nearest-ties-to-max-magnitude mode and the reserved values
 * have no abstract counterpart, so they report -1.
 */
static __inline int
fenv_map_riscv_round_from_hw(
	unsigned int frm)
{
	if (frm >= 4U)
		return -1;

	return (int)frm;
}

/*
 * Converts the frm field to the value FLT_ROUNDS has in that direction.
 *
 * Round to nearest, ties to max magnitude is 4, and a reserved value is -1.
 */
static __inline int
fenv_map_riscv_flt_rounds(
	unsigned int frm)
{
	if (frm == 0U)
		return 1;
	if (frm == 1U)
		return 0;
	if (frm == 2U)
		return 3;
	if (frm == 3U)
		return 2;
	if (frm == 4U)
		return 4;

	return -1;
}

/*
 * Reports whether a RISC-V environment may be loaded into the hardware.
 *
 * The rounding field values 5 and 6 are reserved, and a program that loaded
 * one would take an illegal-instruction fault on its next floating-point
 * operation.  The value 7 means "dynamic" and cannot be held in fcsr.
 */
static __inline int
fenv_map_riscv_env_valid(
	unsigned int fcsr,
	unsigned int reserved)
{
	/* Refuses a word with bits above the flags and the rounding field. */
	if ((fcsr & ~0xffU) != 0U)
		return 0;

	/* Refuses a reserved rounding field. */
	if ((fcsr >> 5) > 4U)
		return 0;

	/* Refuses a nonzero reserved word. */
	if (reserved != 0U)
		return 0;

	return 1;
}

#endif
