/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * keiland-pdf's confinement on zedBSD: only a check.  The caller starts the
 * program with sandbox_spawn, so it is in its sandbox from its first
 * instruction, and the kernel, not the program, keeps it there.  A program
 * started in any other way has no sandbox, and must read no byte.
 */

#include "userland/desktop/pdfhelper/serve.h"

#include <errno.h>
#include <termios.h>

/*
 * Enters the system's confinement: on zedBSD the process is in it already.
 * A sandbox answers the question whether a file is a terminal by "it is
 * not" (ENOTTY) before looking at the descriptor, and elsewhere a
 * descriptor that is not open is EBADF.  Returns 0, or EPERM when the
 * process is not in a sandbox.
 */
int
pdfh_confine(
	const char *parent)
{
	struct termios settings;
	int status;

	/* The sandbox needs no word about who started the process. */
	(void)parent;

	/* Asked of a descriptor no program has open, which no sandbox looks at. */
	status = tcgetattr(-1, &settings);
	if (status == 0 || errno != ENOTTY)
		return EPERM;

	/* Succeeded: the process is in a sandbox. */
	return 0;
}
