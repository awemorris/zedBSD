/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The si_code of a SIGFPE; see <kern/fpe-code.h>.
 */

#include <kern/fpe-code.h>
#include <uapi/signal.h>

/* The x86 vector of the divide error (#DE). */
#define FPE_X86_DIVIDE_ERROR	0

/* The x86 vector of the overflow trap (INTO, #OF). */
#define FPE_X86_OVERFLOW	4

/* The x86 vector of the x87 floating-point error (#MF). */
#define FPE_X86_X87_ERROR	16

/* The x86 vector of the SIMD floating-point error (#XM). */
#define FPE_X86_SIMD_ERROR	19

/* The six exception flags of the x87 status word and of MXCSR, in bits 0 to 5. */
#define FPE_X86_IE	0x01U
#define FPE_X86_DE	0x02U
#define FPE_X86_ZE	0x04U
#define FPE_X86_OE	0x08U
#define FPE_X86_UE	0x10U
#define FPE_X86_PE	0x20U
#define FPE_X86_FLAGS	0x3fU

/* The distance from an MXCSR flag to its mask bit (IM is bit 7, IE is bit 0). */
#define FPE_X86_MXCSR_MASK_SHIFT	7

/* The M68K vectors that are arithmetic. */
#define FPE_M68K_CHK		6
#define FPE_M68K_TRAPCC		7
#define FPE_M68K_FP_BSUN	48
#define FPE_M68K_FP_INEX	49
#define FPE_M68K_FP_DZ		50
#define FPE_M68K_FP_UNFL	51
#define FPE_M68K_FP_OPERR	52
#define FPE_M68K_FP_OVFL	53
#define FPE_M68K_FP_SNAN	54
#define FPE_M68K_FP_UNIMPL	55

/* The MIPS exception codes that are arithmetic. */
#define FPE_MIPS_OVERFLOW	12
#define FPE_MIPS_FPE		15

/* The Cause field of FCSR (bits 12 to 17) and its six flags. */
#define FPE_MIPS_CAUSE_SHIFT	12
#define FPE_MIPS_CAUSE_MASK	0x3fU
#define FPE_MIPS_INEXACT	0x01U
#define FPE_MIPS_UNDERFLOW	0x02U
#define FPE_MIPS_OVERFLOW_FLAG	0x04U
#define FPE_MIPS_DIVIDE_BY_ZERO	0x08U
#define FPE_MIPS_INVALID	0x10U
#define FPE_MIPS_UNIMPLEMENTED	0x20U

/* The exception flags of the ARMv7 VFP. */
#define FPE_ARMV7_IOF		0x01U
#define FPE_ARMV7_DZF		0x02U
#define FPE_ARMV7_OFF		0x04U
#define FPE_ARMV7_UFF		0x08U
#define FPE_ARMV7_IXF		0x10U
#define FPE_ARMV7_IDF		0x80U

/* The SPARC V9 trap type of an integer division by zero. */
#define FPE_SPARCV9_DIVISION	0x28

/* Forward declarations. */
static int fpe_code_x86_flags(unsigned int unmasked);

/*
 * Chooses the code for an x86 arithmetic trap.
 *
 * Vector 16 carries the x87 control and status words and vector 19 carries
 * MXCSR; any other vector is an integer divide error.
 */
int
fpe_code_x86(
	uintptr_t vector,
	uintptr_t status)
{
	uint32_t word;
	unsigned int flags;
	unsigned int masks;
	unsigned int unmasked;

	/* Reports the integer divide error. */
	if (vector == FPE_X86_DIVIDE_ERROR)
		return FPE_INTDIV;

	/* Reports the overflow trap. */
	if (vector == FPE_X86_OVERFLOW)
		return FPE_INTOVF;

	/* Finds the x87 exceptions that were raised and not masked. */
	if (vector == FPE_X86_X87_ERROR) {
		word = (uint32_t)status;
		flags = word & 0xffffU;
		masks = (word >> 16) & 0xffffU;
		unmasked = flags & ~masks & FPE_X86_FLAGS;

		return fpe_code_x86_flags(unmasked);
	}

	/* Finds the SIMD exceptions that were raised and not masked. */
	if (vector == FPE_X86_SIMD_ERROR) {
		word = (uint32_t)status;
		flags = word;
		masks = word >> FPE_X86_MXCSR_MASK_SHIFT;
		unmasked = flags & ~masks & FPE_X86_FLAGS;

		return fpe_code_x86_flags(unmasked);
	}

	/* Anything else this function is given is taken for a division. */
	return FPE_INTDIV;
}

/*
 * Chooses the code for an M68K arithmetic trap from its vector number.
 */
int
fpe_code_m68k(
	uintptr_t vector)
{
	/* Maps the vector to the code. */
	switch (vector) {
	case FPE_M68K_CHK:
		/* A bounds check failed, which is a subscript out of range. */
		return FPE_FLTSUB;
	case FPE_M68K_TRAPCC:
		return FPE_INTOVF;
	case FPE_M68K_FP_BSUN:
		return FPE_FLTINV;
	case FPE_M68K_FP_INEX:
		return FPE_FLTRES;
	case FPE_M68K_FP_DZ:
		return FPE_FLTDIV;
	case FPE_M68K_FP_UNFL:
		return FPE_FLTUND;
	case FPE_M68K_FP_OPERR:
		return FPE_FLTINV;
	case FPE_M68K_FP_OVFL:
		return FPE_FLTOVF;
	case FPE_M68K_FP_SNAN:
		return FPE_FLTINV;
	case FPE_M68K_FP_UNIMPL:
		return FPE_FLTINV;
	default:
		/* The remaining arithmetic vector, 5, is the divide by zero. */
		return FPE_INTDIV;
	}
}

/*
 * Chooses the code for a MIPS arithmetic trap.
 *
 * Exception code 15 carries the FCSR; the first flag raised in its Cause field
 * names the exception.
 */
int
fpe_code_mips(
	uintptr_t exception_code,
	uintptr_t status)
{
	uint32_t cause;

	/* Reports an integer overflow. */
	if (exception_code == FPE_MIPS_OVERFLOW)
		return FPE_INTOVF;

	/* Anything but a floating-point exception is taken for a division. */
	if (exception_code != FPE_MIPS_FPE)
		return FPE_INTDIV;

	/* Takes the Cause field of the FCSR. */
	cause = ((uint32_t)status >> FPE_MIPS_CAUSE_SHIFT) & FPE_MIPS_CAUSE_MASK;

	/* Names the first flag raised. */
	if ((cause & FPE_MIPS_UNIMPLEMENTED) != 0)
		return FPE_FLTINV;
	if ((cause & FPE_MIPS_INVALID) != 0)
		return FPE_FLTINV;
	if ((cause & FPE_MIPS_DIVIDE_BY_ZERO) != 0)
		return FPE_FLTDIV;
	if ((cause & FPE_MIPS_OVERFLOW_FLAG) != 0)
		return FPE_FLTOVF;
	if ((cause & FPE_MIPS_UNDERFLOW) != 0)
		return FPE_FLTUND;
	if ((cause & FPE_MIPS_INEXACT) != 0)
		return FPE_FLTRES;

	/* No flag is set, which leaves the most general code. */
	return FPE_FLTINV;
}

/*
 * Chooses the code for an ARMv7 VFP exception from its exception flags.
 */
int
fpe_code_armv7(
	uintptr_t status)
{
	uint32_t flags;

	/* Takes the exception flags. */
	flags = (uint32_t)status;

	/* Names the first flag raised. */
	if ((flags & FPE_ARMV7_IOF) != 0)
		return FPE_FLTINV;
	if ((flags & FPE_ARMV7_DZF) != 0)
		return FPE_FLTDIV;
	if ((flags & FPE_ARMV7_OFF) != 0)
		return FPE_FLTOVF;
	if ((flags & FPE_ARMV7_UFF) != 0)
		return FPE_FLTUND;
	if ((flags & FPE_ARMV7_IDF) != 0)
		return FPE_FLTUND;
	if ((flags & FPE_ARMV7_IXF) != 0)
		return FPE_FLTRES;

	/* No flag is set, which leaves the most general code. */
	return FPE_FLTINV;
}

/*
 * Chooses the code for a SPARC V9 arithmetic trap.
 *
 * The only arithmetic trap the HAL reports is the integer division by zero.
 */
int
fpe_code_sparcv9(
	uintptr_t trap_type)
{
	/* The trap type is not needed to tell a division by zero. */
	(void)trap_type;

	return FPE_INTDIV;
}

/*
 * Chooses the code for the floating-point exceptions that were raised and not masked.
 *
 * The flags are tried in the order a floating-point trap handler usually
 * reports them: invalid operation, then division by zero, overflow,
 * underflow (a denormal operand counts as one), and inexact.
 */
static int
fpe_code_x86_flags(
	unsigned int unmasked)
{
	/* Names the first exception that was raised. */
	if ((unmasked & FPE_X86_IE) != 0)
		return FPE_FLTINV;
	if ((unmasked & FPE_X86_ZE) != 0)
		return FPE_FLTDIV;
	if ((unmasked & FPE_X86_OE) != 0)
		return FPE_FLTOVF;
	if ((unmasked & FPE_X86_UE) != 0)
		return FPE_FLTUND;
	if ((unmasked & FPE_X86_DE) != 0)
		return FPE_FLTUND;
	if ((unmasked & FPE_X86_PE) != 0)
		return FPE_FLTRES;

	/* No flag is set, which leaves the most general code. */
	return FPE_FLTINV;
}
