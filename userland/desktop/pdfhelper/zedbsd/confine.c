/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * keiland-pdf's confinement on zedBSD: nothing to do.  The caller starts
 * the program with sandbox_spawn, so it is in its sandbox from its first
 * instruction, and the kernel, not the program, keeps it there.
 */

#include "userland/desktop/pdfhelper/serve.h"

/*
 * Enters the system's confinement: on zedBSD the process is in it already.
 * Returns 0.
 */
int
pdfh_confine(
	const char *parent)
{
	/* The sandbox is the kernel's, and it ends the child with its parent's pipes. */
	(void)parent;
	return 0;
}
