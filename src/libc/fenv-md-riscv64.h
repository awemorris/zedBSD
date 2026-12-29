/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_FENV_MD_RISCV64_H
#define LIBC_FENV_MD_RISCV64_H

/*
 * The RISC-V 64-bit machine layer of the floating-point environment.
 *
 * The exception flags are fflags, the rounding direction is frm, and both
 * are views of fcsr.  RISC-V has no trap on a floating-point exception.
 */

#include <fenv.h>
#include "fenv-map.h"

/* Reads the whole floating-point control and status register. */
static __inline unsigned int
fenv_riscv_read_fcsr(void)
{
	unsigned long value;

	__asm__ volatile("frcsr %0" : "=r"(value) : : "memory");

	return (unsigned int)value;
}

/* Writes the whole floating-point control and status register. */
static __inline void
fenv_riscv_write_fcsr(
	unsigned int fcsr)
{
	unsigned long value;

	value = fcsr;
	__asm__ volatile("fscsr %0" : : "r"(value) : "memory");
}

/* Reads the accrued exception flags. */
static __inline unsigned int
fenv_riscv_read_fflags(void)
{
	unsigned long value;

	__asm__ volatile("csrr %0, fflags" : "=r"(value) : : "memory");

	return (unsigned int)value;
}

/* Reads the rounding mode field. */
static __inline unsigned int
fenv_riscv_read_frm(void)
{
	unsigned long value;

	__asm__ volatile("csrr %0, frm" : "=r"(value) : : "memory");

	return (unsigned int)value;
}

/* Returns the flags among the requested ones that are raised. */
static __inline unsigned int
fenv_md_test(
	unsigned int flags)
{
	return fenv_map_riscv_flags_from_hw(fenv_riscv_read_fflags()) & flags;
}

/* Lowers the requested flags. */
static __inline void
fenv_md_clear(
	unsigned int flags)
{
	unsigned long hardware;

	hardware = fenv_map_riscv_flags_to_hw(flags);
	__asm__ volatile("csrc fflags, %0" : : "r"(hardware) : "memory");
}

/* Raises the requested flags. */
static __inline void
fenv_md_raise(
	unsigned int flags)
{
	unsigned long hardware;

	hardware = fenv_map_riscv_flags_to_hw(flags);
	__asm__ volatile("csrs fflags, %0" : : "r"(hardware) : "memory");
}

/* Reports the rounding direction, or -1 for a mode that has no abstract name. */
static __inline int
fenv_md_get_round(void)
{
	return fenv_map_riscv_round_from_hw(fenv_riscv_read_frm());
}

/* Reports the value FLT_ROUNDS has in the current direction. */
static __inline int
fenv_md_flt_rounds(void)
{
	return fenv_map_riscv_flt_rounds(fenv_riscv_read_frm());
}

/* Sets the rounding direction. */
static __inline void
fenv_md_set_round(
	int direction)
{
	unsigned long frm;

	frm = fenv_map_riscv_round_to_hw(direction);
	__asm__ volatile("csrw frm, %0" : : "r"(frm) : "memory");
}

/* Stores the floating-point control and status register. */
static __inline void
fenv_md_get_env(
	fenv_t *environment)
{
	environment->__fcsr = fenv_riscv_read_fcsr() & 0xffU;
	environment->__reserved = 0U;
}

/* Reports whether the environment may be loaded. */
static __inline int
fenv_md_env_valid(
	const fenv_t *environment)
{
	return fenv_map_riscv_env_valid(environment->__fcsr,
	    environment->__reserved);
}

/* Loads a valid environment. */
static __inline void
fenv_md_set_env(
	const fenv_t *environment)
{
	fenv_riscv_write_fcsr(environment->__fcsr);
}

/* Loads the default environment: nearest and no flag. */
static __inline void
fenv_md_default_env(void)
{
	fenv_riscv_write_fcsr(0U);
}

/* Lowers every flag.  RISC-V has no trap to stop. */
static __inline void
fenv_md_hold(void)
{
	__asm__ volatile("csrc fflags, %0" : : "r"(0x1fUL) : "memory");
}

#endif
