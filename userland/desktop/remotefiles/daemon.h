/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parent of Remote Files, one for each user
 * (docs/architecture/remote-files.md, "The parent and its children").
 */

#ifndef REMOTEFILES_DAEMON_H
#define REMOTEFILES_DAEMON_H

/* Runs the parent until it is not needed or is told to end; program is what its children run.  The value is the exit status. */
int rf_daemon_main(const char *program);

#endif
