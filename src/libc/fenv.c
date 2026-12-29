/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <fenv.h>
#include "fenv-md.h"

/*
 * The floating-point environment of the C library.
 *
 * On x86-64, AArch64 and RISC-V 64 the environment is the hardware's own
 * control and status registers, read and written by the machine layer in
 * fenv-md.h.  On every other architecture the flags and the rounding direction
 * are kept in software and only rounding to nearest exists.  Every function
 * here checks its arguments and leaves the translation to the machine layer.
 */

/*
 * Whether fesetround accepts the directed rounding modes.
 *
 * The library's software floating-point code and its mathematical functions
 * follow the active rounding direction, so all four IEEE modes are enabled by
 * default on hardware targets unless a build overrides this to 0.
 */
#ifndef FENV_DIRECTED_ROUNDING
#define FENV_DIRECTED_ROUNDING 1
#endif

#ifdef __ZED_FENV_HARDWARE
_Static_assert(sizeof(fenv_t) == 8, "fenv_t keeps its size on every architecture");
#endif

/*
 * Lowers the given exception flags.
 *
 * Returns 0 on success and -1 for a bit that is not an exception.
 */
int
feclearexcept(
	int exceptions)
{
	if ((exceptions & ~FE_ALL_EXCEPT) != 0)
		return -1;

	/* Lowers the flags in the floating-point unit. */
	fenv_md_clear((unsigned int)exceptions);

	/* Succeeded: the flags are lowered. */
	return 0;
}

/*
 * Stores the current floating-point environment.
 *
 * Returns 0 on success and -1 when there is nowhere to store it.
 */
int
fegetenv(
	fenv_t *environment)
{
	if (environment == 0)
		return -1;

	/* Copies the control state and the flags. */
	fenv_md_get_env(environment);

	/* Succeeded: the environment is stored. */
	return 0;
}

/*
 * Stores the given exception flags.
 *
 * Returns 0 on success and -1 for a missing destination or a bit that is not
 * an exception.
 */
int
fegetexceptflag(
	fexcept_t *flag,
	int exceptions)
{
	if (flag == 0 || (exceptions & ~FE_ALL_EXCEPT) != 0)
		return -1;

	/* Copies the requested flags that are raised. */
	*flag = fenv_md_test((unsigned int)exceptions);

	/* Succeeded: the flags are stored. */
	return 0;
}

/*
 * Reports the current rounding direction.
 *
 * Returns a FE_* value, or -1 when the hardware is in a mode that has no FE_*
 * name.
 */
int
fegetround(void)
{
	int direction;

	/* Reads the direction from the floating-point unit. */
	direction = fenv_md_get_round();

	/* Reports the direction. */
	return direction;
}

/*
 * Stores the environment, lowers every flag and stops every trap.
 *
 * Returns 0 on success and -1 when there is nowhere to store it.
 */
int
feholdexcept(
	fenv_t *environment)
{
	if (environment == 0)
		return -1;

	/* Saves the environment the caller will restore. */
	fenv_md_get_env(environment);

	/* Enters non-stop mode with no flag raised. */
	fenv_md_hold();

	/* Succeeded: the caller runs with no flag and no trap. */
	return 0;
}

/*
 * Raises the given exception flags.
 *
 * Returns 0 on success and -1 for a bit that is not an exception.
 */
int
feraiseexcept(
	int exceptions)
{
	if ((exceptions & ~FE_ALL_EXCEPT) != 0)
		return -1;

	/* Raises the flags in the floating-point unit. */
	fenv_md_raise((unsigned int)exceptions);

	/* Succeeded: the flags are raised. */
	return 0;
}

/*
 * Installs a floating-point environment.
 *
 * Returns 0 on success.  Returns -1, and changes nothing, for a null pointer
 * and for an environment the hardware cannot take without a fault or without
 * leaving the modes this library supports.
 */
int
fesetenv(
	const fenv_t *environment)
{
	int valid;

	/* Installs the default environment. */
	if (environment == FE_DFL_ENV) {
		fenv_md_default_env();

		/* Succeeded: the default environment is installed. */
		return 0;
	}

	if (environment == 0)
		return -1;

	/* Refuses an environment that would fault when it is loaded. */
	valid = fenv_md_env_valid(environment);
	if (valid == 0)
		return -1;

	/* Loads the saved control state and flags. */
	fenv_md_set_env(environment);

	/* Succeeded: the environment is installed. */
	return 0;
}

/*
 * Sets the given exception flags to the saved state.
 *
 * Returns 0 on success and -1 for a missing source or a bit that is not an
 * exception.
 */
int
fesetexceptflag(
	const fexcept_t *flag,
	int exceptions)
{
	unsigned int mask;

	if (flag == 0 || (exceptions & ~FE_ALL_EXCEPT) != 0)
		return -1;

	mask = (unsigned int)exceptions;

	/* Lowers the requested flags and raises the ones the saved state had. */
	fenv_md_clear(mask);
	fenv_md_raise(*flag & mask);

	/* Succeeded: the flags match the saved state. */
	return 0;
}

/*
 * Sets the rounding direction.
 *
 * Returns 0 on success and non-zero, with the direction unchanged, for a
 * direction this build does not support.
 */
int
fesetround(
	int rounding)
{
	int supported;

	supported = 0;

	/* Round to nearest is the one direction every architecture has. */
	if (rounding == FE_TONEAREST)
		supported = 1;

#ifdef __ZED_FENV_HARDWARE
	/* The directed directions need the rest of the library to follow them. */
	if (FENV_DIRECTED_ROUNDING != 0) {
		if (rounding == FE_TOWARDZERO)
			supported = 1;
		if (rounding == FE_DOWNWARD)
			supported = 1;
		if (rounding == FE_UPWARD)
			supported = 1;
	}
#endif

	if (supported == 0)
		return -1;

	/* Writes the direction. */
	fenv_md_set_round(rounding);

	/* Succeeded: the direction is in force. */
	return 0;
}

/*
 * Reports which of the given exception flags are raised.
 *
 * Returns the raised flags among the requested ones, or 0 for a bit that is
 * not an exception.
 */
int
fetestexcept(
	int exceptions)
{
	unsigned int raised;

	if ((exceptions & ~FE_ALL_EXCEPT) != 0)
		return 0;

	/* Reads the flags. */
	raised = fenv_md_test((unsigned int)exceptions);

	/* Reports the raised flags. */
	return (int)raised;
}

/*
 * Installs a saved environment and then raises the flags that were raised
 * before.
 *
 * Returns 0 on success and -1, with nothing changed, when the environment is
 * refused.
 */
int
feupdateenv(
	const fenv_t *environment)
{
	unsigned int raised;
	int status;

	/* Remembers the flags that are raised now. */
	raised = fenv_md_test(FE_ALL_EXCEPT);

	/* Installs the saved environment. */
	status = fesetenv(environment);
	if (status != 0)
		return -1;

	/* Raises the remembered flags in the installed environment. */
	fenv_md_raise(raised);

	/* Succeeded: the flags are merged. */
	return 0;
}

#ifdef __ZED_FENV_HARDWARE
/*
 * Reports the value FLT_ROUNDS has now.
 *
 * Returns 0 toward zero, 1 to nearest, 2 toward positive infinity, 3 toward
 * negative infinity, 4 for the RISC-V ties-to-max-magnitude mode, and -1 for a
 * mode with no such number.  A compiler that has no builtin of its own reaches
 * this function through <float.h>.
 */
int
__flt_rounds(void)
{
	int rounds;

	/* Reads the mode from the floating-point unit. */
	rounds = fenv_md_flt_rounds();

	/* Reports the number. */
	return rounds;
}
#endif
