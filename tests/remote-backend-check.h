/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What every backend of Remote Files promises, checked against a real server or
 * a fake one.  The test knows nothing but the table of backend.h, so the same
 * source checks every protocol.
 */

#ifndef TESTS_REMOTE_BACKEND_CHECK_H
#define TESTS_REMOTE_BACKEND_CHECK_H

#include "userland/desktop/remotefiles/backend.h"

/* What the check is made with. */
struct rf_check {
	const struct rf_backend *backend;
	struct rf_target target;		/* an empty folder the test may fill */
	const struct rf_asker *asker;
	int (*cut)(void *context);		/* ends the connection from outside; NULL: skipped */
	int (*stall)(void *context, int on);	/* the server stops answering; NULL: skipped */
	void *context;
};

int rf_backend_check(const struct rf_check *check);	/* the number of failures; one line each on stdout */

#endif
