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

/* Makes the mark. */
void
sessiond_login_shown(
	void)
{
}

/* Removes the mark. */
void
sessiond_login_gone(
	const struct sessiond *daemon)
{
	(void)daemon;
}
