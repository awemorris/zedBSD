/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The default packages the installer offers on its page of what to
 * install.  The helper installs them (sysinst, after the units) and takes
 * their names from its settings file; the installer reads the same file
 * only to say which they are, and sends the helper a yes or a no.  The
 * helper reads the file again and is the one that decides.
 */

#include "installer.h"

#include "admin/release.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/*
 * Reads the packages' names from the helper's settings file, over the
 * default.  Without the file the default holds.  A file that cannot be
 * read or understood leaves the list empty: the helper refuses the same
 * file, so nothing is offered that could not be installed.  The packages
 * start kept.
 */
void
inst_packages_read(
	struct inst_app *app)
{
	struct release_config config;
	char text[RELEASE_CONFIG_MAX + 1U];
	ssize_t count;
	int fd;
	int error;

	/* The default list, and none kept until it is known. */
	release_config_default(&config);
	app->packages_chosen = 0;
	app->packages[0] = '\0';

	/* The settings file, when there is one. */
	fd = open(RELEASE_CONFIG, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd >= 0) {
		count = read(fd, text, sizeof(text));
		close(fd);

		/* A file the helper would refuse as too large is not read. */
		if (count < 0 || (size_t)count > RELEASE_CONFIG_MAX)
			return;
		error = release_config_parse(text, (size_t)count, &config);
		if (error != 0)
			return;
	} else if (errno != ENOENT) {
		return;
	}

	/* The names the helper will install, kept by default. */
	(void)snprintf(app->packages, sizeof(app->packages), "%s", config.packages);
	if (app->packages[0] != '\0')
		app->packages_chosen = 1;
}
