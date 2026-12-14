/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The c17 program: the POSIX.1-2024 c17 utility.
 */

#include "lib/zc.h"
#include "driver/ccd.h"

/*
 * Runs the c17 utility.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Runs the driver with the c17 defaults. */
	status = ccd_main(argc, argv, CCD_UTILITY_C17);

	/* Reports the driver's exit status. */
	return status;
}
