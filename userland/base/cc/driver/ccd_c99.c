/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The c99 program: the POSIX Issue 7 c99 utility, kept as a convenience
 * name for the C99 mode.
 */

#include "lib/zc.h"
#include "driver/ccd.h"

/*
 * Runs the c99 utility.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Runs the driver with the c99 defaults. */
	status = ccd_main(argc, argv, CCD_UTILITY_C99);

	/* Reports the driver's exit status. */
	return status;
}
