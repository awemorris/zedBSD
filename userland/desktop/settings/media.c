/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Whether the Welcome offers "Install to this PC".
 *
 * The compositor tells Settings whether the running system is on install
 * media (KL_MACHINE_INSTALL_MEDIUM in struct kl_machine_install, asked
 * through machine.c).  The offer also needs the installer program and
 * klsudo installed and executable, as App Home's Installer entry uses them.
 */

#include "settings.h"

#include "userland/desktop/paths.h"

#include <unistd.h>

/* The program klsudo starts for the installer's admin action, and klsudo itself. */
#define MEDIA_INSTALLER		KEILAND_BINDIR "/installer"
#define MEDIA_KLSUDO		KEILAND_BINDIR "/klsudo"

/*
 * Tells whether the Welcome offers the installer: the desktop reported
 * install media, and both the installer and klsudo are executable.
 * Returns 1 when it does, else 0.
 */
int
se_install_offered(
	const struct kl_machine_install *install)
{
	int status;

	/* Only a system the desktop reports as running from install media. */
	if (install == NULL || (install->flags & KL_MACHINE_INSTALL_MEDIUM) == 0U)
		return 0;

	/* The program the button starts, and klsudo that asks the person to allow it. */
	status = access(MEDIA_INSTALLER, X_OK);
	if (status != 0)
		return 0;
	status = access(MEDIA_KLSUDO, X_OK);
	if (status != 0)
		return 0;

	/* Succeeded: the Welcome offers the installer. */
	return 1;
}
