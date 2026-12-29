/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_FENV_MD_X86_64_H
#define LIBC_FENV_MD_X86_64_H

/*
 * The x86-64 machine layer of the floating-point environment.
 *
 * A program on this architecture uses two units at once: SSE for float and
 * double, and the x87 for long double.  The exception flags are the union of
 * the two units' flags, and the rounding direction is written to both so that
 * neither disagrees with the other.  The x87 control word is the one that is
 * read back.
 */

#include <fenv.h>
#include "fenv-map.h"

/*
 * The x87 environment as fnstenv stores it in the 32-bit protected-mode
 * format: the control word, the status word, the tag word and four words of
 * instruction and operand pointers.  Only the low 16 bits of the first three
 * words carry data.
 */
struct fenv_x87_image {
	unsigned int control;
	unsigned int status;
	unsigned int tag;
	unsigned int pointers[4];
};

/*
 * The mask of the MXCSR bits this CPU implements, or zero before it has been
 * read.  It is read once with fxsave and kept, because a CPU's mask never
 * changes.  Two threads that read it at the same moment store the same value.
 */
static unsigned int fenv_x86_mxcsr_mask;

/* Reads the SSE control and status register. */
static __inline unsigned int
fenv_x86_read_mxcsr(void)
{
	unsigned int mxcsr;

	__asm__ volatile("stmxcsr %0" : "=m"(mxcsr) : : "memory");

	return mxcsr;
}

/* Loads the SSE control and status register. */
static __inline void
fenv_x86_write_mxcsr(
	unsigned int mxcsr)
{
	__asm__ volatile("ldmxcsr %0" : : "m"(mxcsr) : "memory");
}

/* Reads the x87 control word. */
static __inline unsigned int
fenv_x86_read_control(void)
{
	unsigned short control;

	__asm__ volatile("fnstcw %0" : "=m"(control) : : "memory");

	return control;
}

/* Loads the x87 control word. */
static __inline void
fenv_x86_write_control(
	unsigned int control)
{
	unsigned short word;

	word = (unsigned short)control;
	__asm__ volatile("fldcw %0" : : "m"(word) : "memory");
}

/* Reads the x87 status word. */
static __inline unsigned int
fenv_x86_read_status(void)
{
	unsigned short status;

	__asm__ volatile("fnstsw %0" : "=a"(status) : : "memory");

	return status;
}

/* Reads the mask of the MXCSR bits this CPU implements. */
static __inline unsigned int
fenv_x86_get_mxcsr_mask(void)
{
	unsigned char area[512] __attribute__((aligned(16)));
	unsigned int mask;

	/* Answers from the value read earlier. */
	if (fenv_x86_mxcsr_mask != 0U)
		return fenv_x86_mxcsr_mask;

	/* Asks the CPU through the mask field of the fxsave image. */
	__asm__ volatile("fxsave %0" : "=m"(area) : : "memory");
	mask = (unsigned int)area[28];
	mask |= (unsigned int)area[29] << 8;
	mask |= (unsigned int)area[30] << 16;
	mask |= (unsigned int)area[31] << 24;

	/* A CPU that reports no mask accepts every bit but denormals-are-zero. */
	if (mask == 0U)
		mask = FENV_MAP_X86_MXCSR_MASK_DEFAULT;

	fenv_x86_mxcsr_mask = mask;

	return mask;
}

/* Returns the flags among the requested ones that either unit has raised. */
static __inline unsigned int
fenv_md_test(
	unsigned int flags)
{
	unsigned int hardware;

	/* Combines the x87 flags and the SSE flags. */
	hardware = fenv_x86_read_status() | fenv_x86_read_mxcsr();

	return fenv_map_x86_flags_from_hw(hardware) & flags;
}

/* Lowers the requested flags in both units. */
static __inline void
fenv_md_clear(
	unsigned int flags)
{
	struct fenv_x87_image image;
	unsigned int hardware;

	hardware = fenv_map_x86_flags_to_hw(flags);

	/* Lowers the x87 flags through the stored environment. */
	__asm__ volatile("fnstenv %0" : "=m"(image) : : "memory");
	image.status &= ~hardware;
	__asm__ volatile("fldenv %0" : : "m"(image) : "memory");

	/* Lowers the SSE flags. */
	fenv_x86_write_mxcsr(fenv_x86_read_mxcsr() & ~hardware);
}

/* Raises the requested flags in the SSE unit, which the program reads back. */
static __inline void
fenv_md_raise(
	unsigned int flags)
{
	fenv_x86_write_mxcsr(fenv_x86_read_mxcsr() |
	    fenv_map_x86_flags_to_hw(flags));
}

/* Reports the rounding direction, which the x87 control word holds. */
static __inline int
fenv_md_get_round(void)
{
	return fenv_map_x86_round_from_hw((fenv_x86_read_control() >> 10) & 3U);
}

/* Reports the value FLT_ROUNDS has in the current direction. */
static __inline int
fenv_md_flt_rounds(void)
{
	return fenv_map_x86_flt_rounds((fenv_x86_read_control() >> 10) & 3U);
}

/* Sets the rounding direction of both units. */
static __inline void
fenv_md_set_round(
	int direction)
{
	unsigned int control;
	unsigned int mxcsr;
	unsigned int rc;

	rc = fenv_map_x86_round_to_hw(direction);

	/* Sets the x87 direction, bits 10 and 11 of the control word. */
	control = fenv_x86_read_control();
	control = (control & ~0x0c00U) | (rc << 10);
	fenv_x86_write_control(control);

	/* Sets the SSE direction, bits 13 and 14 of MXCSR. */
	mxcsr = fenv_x86_read_mxcsr();
	mxcsr = (mxcsr & ~0x6000U) | (rc << 13);
	fenv_x86_write_mxcsr(mxcsr);
}

/* Stores the control word, the flags and MXCSR. */
static __inline void
fenv_md_get_env(
	fenv_t *environment)
{
	environment->__control_word = (unsigned short)fenv_x86_read_control();
	environment->__status_word = (unsigned short)(fenv_x86_read_status() & 0x3fU);
	environment->__mxcsr = fenv_x86_read_mxcsr();
}

/* Reports whether the environment may be loaded without a fault. */
static __inline int
fenv_md_env_valid(
	const fenv_t *environment)
{
	return fenv_map_x86_env_valid(environment->__control_word,
	    environment->__status_word,
	    environment->__mxcsr,
	    fenv_x86_get_mxcsr_mask());
}

/* Loads a valid environment into both units. */
static __inline void
fenv_md_set_env(
	const fenv_t *environment)
{
	struct fenv_x87_image image;

	/* Loads the control word and the flags, and keeps the rest of the x87 state. */
	__asm__ volatile("fnstenv %0" : "=m"(image) : : "memory");
	image.control = (image.control & 0xffff0000U) | environment->__control_word;
	image.status = (image.status & ~0xffU) | (environment->__status_word & 0x3fU);
	__asm__ volatile("fldenv %0" : : "m"(image) : "memory");

	/* Loads the SSE control and status register. */
	fenv_x86_write_mxcsr(environment->__mxcsr);
}

/* Loads the default environment: nearest, every trap masked, no flag. */
static __inline void
fenv_md_default_env(void)
{
	fenv_t environment;

	environment.__control_word = 0x037f;
	environment.__status_word = 0;
	environment.__mxcsr = 0x1f80;
	fenv_md_set_env(&environment);
}

/* Lowers every flag and masks every trap in both units. */
static __inline void
fenv_md_hold(void)
{
	/* Lowers the x87 flags and masks the x87 traps. */
	__asm__ volatile("fnclex" : : : "memory");
	fenv_x86_write_control(fenv_x86_read_control() | 0x3fU);

	/* Lowers the SSE flags and masks the SSE traps. */
	fenv_x86_write_mxcsr((fenv_x86_read_mxcsr() & ~0x3fU) | 0x1f80U);
}

#endif
