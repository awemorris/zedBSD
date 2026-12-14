/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Receive Mode of the mailx utility.  Until it is built, the program says that
 * it is not available.
 */

#include "userland/base/mailx/mailx.h"

#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/*
 * Runs Receive Mode.
 *
 * Gives the exit status, which is 1 while Receive Mode is not available.
 */
int
mx_receive_main(
	int argc,
	char **argv,
	const char *options)
{
	UNUSED_PARAMETER(argc);
	UNUSED_PARAMETER(argv);
	UNUSED_PARAMETER(options);

	/* Says that the mode cannot be run. */
	fprintf(stderr, "mailx: receive mode: not available\n");

	/* The mode failed to start. */
	return 1;
}
