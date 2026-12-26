/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the About card says (about.h): the program's name, its version, the
 * commit it was built from, and, on a system that has uname, the system it
 * runs on.  The build gives this file alone the commit (SHELL_BUILD_COMMIT),
 * so that a new commit compiles only it again.
 */

#include "shell/about.h"
#include "shell/shell.h"
#include "shell/version.h"

#include <stdio.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/utsname.h>
#endif

/* The commit the program is built from, as ten digits; "unknown" for a build that does not say. */
#ifndef SHELL_BUILD_COMMIT
#define SHELL_BUILD_COMMIT	"unknown"
#endif

static void about_system(char *line, size_t size);

/*
 * Writes the lines of the About card, the program's name first, and returns
 * how many there are (three, or four where the system names itself).
 */
unsigned
shell_about_lines(
	char lines[SHELL_ABOUT_LINES][SHELL_ABOUT_LINE])
{
	unsigned count;

	/* The program's name as its menu calls it, its version and the commit it was built from. */
	(void)snprintf(lines[0], SHELL_ABOUT_LINE, "%s", SHELL_MENU_NAME);
	(void)snprintf(lines[1], SHELL_ABOUT_LINE, "Version %s", SHELL_VERSION);
	(void)snprintf(lines[2], SHELL_ABOUT_LINE, "Build %s", SHELL_BUILD_COMMIT);
	count = 3U;

	/* The system it runs on, where the system says. */
	about_system(lines[3], SHELL_ABOUT_LINE);
	if (lines[3][0] != '\0')
		count = 4U;

	/* Succeeded: the lines are written. */
	return count;
}

/* Writes the line of the system (its release and version), or nothing on a system without uname (Windows). */
static void
about_system(
	char *line,
	size_t size)
{
#if !defined(_WIN32)
	struct utsname name;
	size_t length;
	int status;
	int named;

	/* The names of the system running. */
	line[0] = '\0';
	status = uname(&name);
	if (status != 0)
		return;

	/* A version that begins with the system's name already says the release (zedBSD's does): it stands alone. */
	length = strlen(name.sysname);
	named = strncmp(name.version, name.sysname, length);
	if (length != 0U && named == 0) {
		(void)snprintf(line, size, "%s", name.version);
		return;
	}

	/* Otherwise the name, the release and the version. */
	(void)snprintf(line, size, "%s %s %s", name.sysname, name.release, name.version);
#else
	(void)size;
	line[0] = '\0';
#endif
}
