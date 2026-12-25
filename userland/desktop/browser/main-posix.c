/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry of the program on a POSIX system: the command line goes to
 * browser_main (main.c).  The storage backend is not wrapped here
 * (shell_storage_wrap).  The user's file of settings can choose the
 * JavaScript compiler of a program started without the environment variable.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser-main.h"
#include "shell/shell.h"

/* The user's settings of the browser, under the home directory: lines NAME=VALUE. */
#define MAIN_SETTINGS_FILE	".config/keiland/browser.conf"

/* The setting that stands for BROWSER_JIT, up to its value. */
#define MAIN_SETTING_JIT	"jit="

/* The longest path of the settings and the longest line read of them, with the NUL. */
#define MAIN_PATH_MAX		1024U
#define MAIN_LINE_MAX		512U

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
 * Takes the JavaScript compiler's mode from the user's settings (the last
 * line jit=VALUE), for a program started from the desktop, where no
 * environment variable can be given.  BROWSER_JIT in the environment wins,
 * and the engine ignores a value it does not know.  This runs before any
 * thread exists, so changing the environment is safe.  Without a home or the
 * file nothing changes.
 */
static void
export_jit_setting(void)
{
	char path[MAIN_PATH_MAX];
	char line[MAIN_LINE_MAX];
	const char *given;
	const char *home;
	size_t prefix_length;
	FILE *file;
	int written;
	int same;

	/* The environment has the last word. */
	given = getenv("BROWSER_JIT");
	if (given != NULL)
		return;

	/* The file in the user's home. */
	home = getenv("HOME");
	if (home == NULL || home[0] == '\0')
		return;
	written = snprintf(path, sizeof(path), "%s/%s", home, MAIN_SETTINGS_FILE);
	if (written < 0 || (size_t)written >= sizeof(path))
		return;
	file = fopen(path, "r");
	if (file == NULL)
		return;

	/* Each line of the setting, the later one over the earlier. */
	prefix_length = strlen(MAIN_SETTING_JIT);
	while (fgets(line, (int)sizeof(line), file) != NULL) {
		same = strncmp(line, MAIN_SETTING_JIT, prefix_length);
		if (same != 0)
			continue;
		line[strcspn(line, "\r\n")] = '\0';
		(void)setenv("BROWSER_JIT", line + prefix_length, 1);
	}
	fclose(file);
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

	/* The compiler the user chose. */
	export_jit_setting();

	/* The program's own entry does everything. */
	return browser_main(argc, argv);
}
