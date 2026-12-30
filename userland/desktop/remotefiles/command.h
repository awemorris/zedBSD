/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The remotefiles command: adding, listing, connecting, disconnecting and
 * removing servers from a terminal (docs/architecture/remote-files.md, "The
 * command").
 */

#ifndef REMOTEFILES_COMMAND_H
#define REMOTEFILES_COMMAND_H

/* Runs the command; the value is the exit status: 0, 1 (it could not be done) or 2 (how it was called). */
int rf_command_main(int argc, char **argv);

#endif
