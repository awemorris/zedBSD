/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The c11 program: C11 with the options of the c17 utility (a
 * convenience name, as c99 is for C99; POSIX does not define c11).
 */

#include "lib/zc.h"
#include "driver/ccd.h"

/*
 * Runs the c11 utility.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Runs the driver with the c11 defaults. */
	status = ccd_main(argc, argv, CCD_UTILITY_C11);

	/* Reports the driver's exit status. */
	return status;
}
