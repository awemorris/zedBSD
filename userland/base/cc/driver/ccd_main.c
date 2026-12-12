/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cc program: the traditional C compiler command, C89 with the
 * extensions zedBSD's headers need.
 */

#include "lib/zc.h"
#include "driver/ccd.h"

/*
 * Runs the cc utility.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Runs the driver with the cc defaults. */
	status = ccd_main(argc, argv, CCD_UTILITY_CC);

	/* Reports the driver's exit status. */
	return status;
}
