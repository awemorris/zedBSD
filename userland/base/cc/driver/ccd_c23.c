/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The c23 program: C23 with the options of the c17 utility (a
 * convenience name; POSIX does not define c23).
 */

#include "lib/zc.h"
#include "driver/ccd.h"

/*
 * Runs the c23 utility.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Runs the driver with the c23 defaults. */
	status = ccd_main(argc, argv, CCD_UTILITY_C23);

	/* Reports the driver's exit status. */
	return status;
}
