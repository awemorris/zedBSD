/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The list of the protocols (backends.h).  A new protocol is one table and
 * one line here.
 */

#include "userland/desktop/remotefiles/backends.h"

#include <string.h>

#include "userland/desktop/remotefiles/sftp.h"
#include "userland/desktop/remotefiles/smb.h"

/* The tables in the order the app offers them; they live as long as the program. */
const struct rf_backend *const rf_backends[] = {
	&rf_sftp_backend,
	&rf_smb_backend
};

/* How many there are. */
const size_t rf_backend_count = sizeof(rf_backends) / sizeof(rf_backends[0]);

/*
 * Finds the protocol of a URL's scheme.
 */
const struct rf_backend *
rf_backend_find(
	const char *scheme)
{
	size_t index;
	int different;

	/* Compares each table's scheme. */
	for (index = 0; index < rf_backend_count; index++) {
		different = strcmp(rf_backends[index]->scheme, scheme);
		if (different == 0)
			return rf_backends[index];
	}

	/* No protocol has this name. */
	return NULL;
}
