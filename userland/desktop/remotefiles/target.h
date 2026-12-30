/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The URL of a server and a place in it:
 *
 *   sftp://[user@]host[:port][/path]
 *   smb://[[domain;]user@]host[:port][/share[/folder]]
 *
 * A host that is an IPv6 address stands in brackets.  A URL never carries a
 * password.
 */

#ifndef REMOTEFILES_TARGET_H
#define REMOTEFILES_TARGET_H

#include <stddef.h>

#include "userland/desktop/remotefiles/backend.h"

/* A server and a place in it, as text that is owned. */
struct rf_place {
	char scheme[16];
	char host[256];
	unsigned port;		/* 0: the usual one */
	char user[256];
	char domain[256];
	char place[256];
	char folder[1024];
};

int rf_place_read(const char *url, struct rf_place *place);			/* 0, EINVAL or ENAMETOOLONG */
int rf_place_write(const struct rf_place *place, char *url, size_t size);	/* 0 or ENAMETOOLONG */
void rf_place_target(const struct rf_place *place, const char *key_file, struct rf_target *target);	/* points into place */

#endif
