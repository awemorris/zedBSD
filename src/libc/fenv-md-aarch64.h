/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_FENV_MD_AARCH64_H
#define LIBC_FENV_MD_AARCH64_H

/*
 * The AArch64 machine layer of the floating-point environment.
 *
 * The exception flags live in the low five bits of FPSR, and the rounding
 * direction in the RMode field of FPCR.  The trap-enable bits of FPCR are
 * never set by this library, so the flags are always sticky and silent.
 */

#include <fenv.h>
#include "fenv-map.h"

/* Reads the floating-point control register. */
static __inline unsigned int
fenv_aarch64_read_fpcr(void)
{
	unsigned long value;

	__asm__ volatile("mrs %0, fpcr" : "=r"(value) : : "memory");

	return (unsigned int)value;
}

/* Writes the floating-point control register. */
static __inline void
fenv_aarch64_write_fpcr(
	unsigned int fpcr)
{
	unsigned long value;

	value = fpcr;
	__asm__ volatile("msr fpcr, %0" : : "r"(value) : "memory");
}

/* Reads the floating-point status register. */
static __inline unsigned int
fenv_aarch64_read_fpsr(void)
{
	unsigned long value;

	__asm__ volatile("mrs %0, fpsr" : "=r"(value) : : "memory");

	return (unsigned int)value;
}

/* Writes the floating-point status register. */
static __inline void
fenv_aarch64_write_fpsr(
	unsigned int fpsr)
{
	unsigned long value;

	value = fpsr;
	__asm__ volatile("msr fpsr, %0" : : "r"(value) : "memory");
}

/* Returns the flags among the requested ones that are raised. */
static __inline unsigned int
fenv_md_test(
	unsigned int flags)
{
	return fenv_map_arm64_flags_from_hw(fenv_aarch64_read_fpsr()) & flags;
}

/* Lowers the requested flags. */
static __inline void
fenv_md_clear(
	unsigned int flags)
{
	fenv_aarch64_write_fpsr(fenv_aarch64_read_fpsr() &
	    ~fenv_map_arm64_flags_to_hw(flags));
}

/* Raises the requested flags. */
static __inline void
fenv_md_raise(
	unsigned int flags)
{
	fenv_aarch64_write_fpsr(fenv_aarch64_read_fpsr() |
	    fenv_map_arm64_flags_to_hw(flags));
}

/* Reports the rounding direction. */
static __inline int
fenv_md_get_round(void)
{
	return fenv_map_arm64_round_from_hw((fenv_aarch64_read_fpcr() >> 22) & 3U);
}

/* Reports the value FLT_ROUNDS has in the current direction. */
static __inline int
fenv_md_flt_rounds(void)
{
	return fenv_map_arm64_flt_rounds((fenv_aarch64_read_fpcr() >> 22) & 3U);
}

/* Sets the rounding direction. */
static __inline void
fenv_md_set_round(
	int direction)
{
	unsigned int fpcr;

	fpcr = fenv_aarch64_read_fpcr();
	fpcr = (fpcr & ~0x00c00000U) |
	    (fenv_map_arm64_round_to_hw(direction) << 22);
	fenv_aarch64_write_fpcr(fpcr);
}

/* Stores the bits of FPCR and FPSR that an environment owns. */
static __inline void
fenv_md_get_env(
	fenv_t *environment)
{
	environment->__fpcr = fenv_aarch64_read_fpcr() & FENV_MAP_ARM64_FPCR_MASK;
	environment->__fpsr = fenv_aarch64_read_fpsr() & FENV_MAP_ARM64_FPSR_MASK;
}

/* Reports whether the environment may be loaded. */
static __inline int
fenv_md_env_valid(
	const fenv_t *environment)
{
	return fenv_map_arm64_env_valid(environment->__fpcr, environment->__fpsr);
}

/*
 * Loads the bits an environment owns and keeps every other bit of the
 * registers, which include the trap enables and implementation controls.
 */
static __inline void
fenv_md_set_env(
	const fenv_t *environment)
{
	unsigned int fpcr;
	unsigned int fpsr;

	fpcr = fenv_aarch64_read_fpcr() & ~FENV_MAP_ARM64_FPCR_MASK;
	fpcr |= environment->__fpcr;
	fenv_aarch64_write_fpcr(fpcr);

	fpsr = fenv_aarch64_read_fpsr() & ~FENV_MAP_ARM64_FPSR_MASK;
	fpsr |= environment->__fpsr;
	fenv_aarch64_write_fpsr(fpsr);
}

/* Loads the default environment: nearest, no flag, no alternate mode. */
static __inline void
fenv_md_default_env(void)
{
	fenv_t environment;

	environment.__fpcr = 0U;
	environment.__fpsr = 0U;
	fenv_md_set_env(&environment);
}

/* Lowers every flag and disables every trap. */
static __inline void
fenv_md_hold(void)
{
	fenv_aarch64_write_fpsr(fenv_aarch64_read_fpsr() & ~0x9fU);
	fenv_aarch64_write_fpcr(fenv_aarch64_read_fpcr() & ~0x9f00U);
}

#endif
