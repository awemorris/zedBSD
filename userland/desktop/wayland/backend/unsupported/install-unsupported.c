/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Install tag and install-medium stub for systems without zedBSD's
 * installer and sysinst version metadata (Linux and FreeBSD): reports an
 * empty release tag and zero flags.
 */

#include "userland/desktop/wayland/backend/backend-private.h"

#include <errno.h>
#include <string.h>

/*
 * Reports no installed release tag and no install medium.  Returns 0, or
 * EINVAL.
 */
int
kl_backend_install_read(
	struct kl_backend_install *install)
{
	/* Requires an output structure. */
	if (install == NULL)
		return EINVAL;

	/* Reports empty release tag and zero flags. */
	memset(install, 0, sizeof(*install));
	return 0;
}
