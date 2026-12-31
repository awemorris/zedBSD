/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * remotefiles: the servers of Remote Files in a window (window.h) when it is
 * started without arguments, else from a terminal (command.h).
 */

#include "userland/desktop/remotefiles/command.h"
#include "userland/desktop/remotefiles/window.h"

/*
 * Opens the window, or runs the command.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Without arguments, the window; without a desktop, the command says how it is called. */
	if (argc == 1) {
		status = rf_window_main();
		if (status >= 0)
			return status;
	}

	/* Succeeded or not as the command says. */
	status = rf_command_main(argc, argv);
	return status;
}
