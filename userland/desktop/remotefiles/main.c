/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * remotefiles: the servers of Remote Files from a terminal (command.h).
 */

#include "userland/desktop/remotefiles/command.h"

/*
 * Runs the command.
 */
int
main(
	int argc,
	char **argv)
{
	/* Succeeded or not as the command says. */
	return rf_command_main(argc, argv);
}
