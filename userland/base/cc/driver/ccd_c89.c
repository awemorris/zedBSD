/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The c89 program: the XPG4 c89 utility, C89 with strict diagnostics.
 */

#include "lib/zc.h"
#include "driver/ccd.h"

/*
 * Runs the c89 utility.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Runs the driver with the c89 defaults. */
	status = ccd_main(argc, argv, CCD_UTILITY_C89);

	/* Reports the driver's exit status. */
	return status;
}
