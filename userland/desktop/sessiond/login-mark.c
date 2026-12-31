/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mark that the login screen or a desktop is on the display now
 * (KERN_LOGIN_SHOWN): an empty file that is there only while one is.
 */

#include "sessiond.h"
#include "userland/base/service/service-config.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

/* The mark's path (a test names one of its own). */
#ifndef SESSIOND_LOGIN_MARK
#define SESSIOND_LOGIN_MARK	KERN_LOGIN_SHOWN
#endif

/*
 * Makes the mark when the login screen or a desktop takes the display.
 *
 * A mark that is there already is left as it is, so that a reader sees the
 * same file from the greeter to the session after it.  A mark that cannot
 * be made is only noted.
 */
void
sessiond_login_shown(
	void)
{
	int descriptor;
	int error;

	/* Only a new file: one already there stands for the screen as it was. */
	descriptor = open(SESSIOND_LOGIN_MARK, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
	if (descriptor < 0) {
		if (errno != EEXIST)
			sessiond_log("SESSIOND LOGIN mark errno=%d", errno);
		return;
	}

	/* Everyone may look at it, whatever sessiond's umask is. */
	error = fchmod(descriptor, 0644);
	if (error != 0)
		sessiond_log("SESSIOND LOGIN mark mode errno=%d", errno);
	(void)close(descriptor);
}

/*
 * Removes the mark when nothing of the graphical login is left on the
 * display.  A greeter that daemon still holds on the screen keeps it; with
 * a NULL daemon it goes whatever sessiond holds.
 */
void
sessiond_login_gone(
	const struct sessiond *daemon)
{
	int error;

	/* The greeter left on the screen still shows. */
	if (daemon != NULL && daemon->greeter_pid > 0)
		return;

	/* A mark that is not there is already gone. */
	error = unlink(SESSIOND_LOGIN_MARK);
	if (error != 0 && errno != ENOENT)
		sessiond_log("SESSIOND LOGIN unmark errno=%d", errno);
}
