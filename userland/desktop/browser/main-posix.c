/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry of the program on a POSIX system: the command line goes to
 * browser_main (main.c).  The storage backend is not wrapped here
 * (shell_storage_wrap).
 */

#include <stdlib.h>
#include <string.h>

#include "browser-main.h"
#include "shell/shell.h"

/*
 * Leaves the storage backend as it is (shell.h).
 */
int
shell_storage_wrap(
	const struct browser_storage_calls **calls,
	void **context)
{
	(void)calls;
	(void)context;

	/* Succeeded: nothing to wrap. */
	return 0;
}

/*
 * Makes the compositor named by the last --display= argument the default one
 * of this process.  The window connects with that argument, but the audio
 * output finds its compositor from WAYLAND_DISPLAY only; without this the two
 * can reach different compositors and the sound goes nowhere.  This runs
 * before any thread exists, so changing the environment is safe.  A failure
 * is ignored: the window still connects with the argument.
 */
static void
export_display_argument(
	int argc,
	char **argv)
{
	const char *value = NULL;
	size_t prefix_length = strlen("--display=");
	int i;

	/* The last one wins, as it does for the window. */
	for (i = 1; i < argc; i++) {
		if (strncmp(argv[i], "--display=", prefix_length) == 0) {
			value = argv[i] + prefix_length;
		}
	}

	/* An empty or missing name leaves the environment as it is. */
	if (value == NULL || value[0] == '\0') {
		return;
	}

	(void)setenv("WAYLAND_DISPLAY", value, 1);
}

/*
 * Runs the program.
 */
int
main(
	int argc,
	char **argv)
{
	/* The audio output must see the same compositor as the window. */
	export_display_argument(argc, argv);

	/* The program's own entry does everything. */
	return browser_main(argc, argv);
}
