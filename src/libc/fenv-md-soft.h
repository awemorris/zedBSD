/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_FENV_MD_SOFT_H
#define LIBC_FENV_MD_SOFT_H

/*
 * The software layer of the floating-point environment, for an architecture
 * this library does not drive the FPU of.
 *
 * The exception flags and the rounding direction are kept per execution
 * context by libc instead of being read from a control register.  The weak
 * process-wide cell below is replaced by a thread-local one in userland when
 * threading is active.  Only rounding to nearest is supported.
 */

#include <fenv.h>

/* The environment of a program that has not installed its own cell. */
static fenv_t fenv_soft_default_environment = { 0U, FE_TONEAREST };

/*
 * Returns the cell that holds the current execution context's environment.
 *
 * The definition here is weak so that the threading layer can supply a cell
 * for each thread.
 */
__attribute__((weak)) fenv_t *
__libc_fenv_location(void)
{
	return &fenv_soft_default_environment;
}

/* Returns the flags among the requested ones that are raised. */
static __inline unsigned int
fenv_md_test(
	unsigned int flags)
{
	return __libc_fenv_location()->__exceptions & flags;
}

/* Lowers the requested flags. */
static __inline void
fenv_md_clear(
	unsigned int flags)
{
	__libc_fenv_location()->__exceptions &= ~flags;
}

/* Raises the requested flags. */
static __inline void
fenv_md_raise(
	unsigned int flags)
{
	__libc_fenv_location()->__exceptions |= flags;
}

/* Reports the rounding direction. */
static __inline int
fenv_md_get_round(void)
{
	return __libc_fenv_location()->__rounding;
}

/* Sets the rounding direction, which can only be to nearest. */
static __inline void
fenv_md_set_round(
	int direction)
{
	__libc_fenv_location()->__rounding = direction;
}

/* Stores the environment. */
static __inline void
fenv_md_get_env(
	fenv_t *environment)
{
	*environment = *__libc_fenv_location();
}

/* Reports whether the environment may be loaded. */
static __inline int
fenv_md_env_valid(
	const fenv_t *environment)
{
	/* Refuses a rounding direction other than to nearest. */
	if (environment->__rounding != FE_TONEAREST)
		return 0;

	/* Refuses a flag outside the five exceptions. */
	if ((environment->__exceptions & ~(unsigned int)FE_ALL_EXCEPT) != 0U)
		return 0;

	return 1;
}

/* Loads a valid environment. */
static __inline void
fenv_md_set_env(
	const fenv_t *environment)
{
	*__libc_fenv_location() = *environment;
}

/* Loads the default environment. */
static __inline void
fenv_md_default_env(void)
{
	fenv_t *environment;

	environment = __libc_fenv_location();
	environment->__exceptions = 0U;
	environment->__rounding = FE_TONEAREST;
}

/* Lowers every flag.  The software layer has no trap to stop. */
static __inline void
fenv_md_hold(void)
{
	__libc_fenv_location()->__exceptions = 0U;
}

#endif
