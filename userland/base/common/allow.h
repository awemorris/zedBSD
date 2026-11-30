/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The allow and deny lists of crontab and at (POSIX cron.allow, cron.deny,
 * at.allow and at.deny): files of user names, one a line, that the system
 * administrator keeps in /etc to say who may submit jobs.
 */

#ifndef USERLAND_BASE_COMMON_ALLOW_H
#define USERLAND_BASE_COMMON_ALLOW_H

#include <sys/types.h>

/*
 * Tells whether a user may use the command the lists are for.
 *
 * When the allow list exists only the users it names may; otherwise, when
 * the deny list exists, everyone but the users it names may; when neither
 * exists only the superuser may.  The superuser may whatever the lists say.
 * A list that exists but cannot be read refuses everyone but the superuser.
 * Returns 1 when the user may and 0 when not.
 */
int allow_check(const char *allow_path, const char *deny_path, uid_t uid, const char *name);

#endif
