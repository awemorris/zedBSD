/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A child of the parent of Remote Files: the process of one registration that
 * is connected, of one test of a connection, or of clearing away a removed
 * registration (docs/architecture/remote-files.md, "The child").
 */

#ifndef REMOTEFILES_CHILD_H
#define REMOTEFILES_CHILD_H

/* Runs a child over its wire to the parent, which it closes.  The value is the exit status: 0, 1 (it may be started again), 76 (it did not end in time) or 78 (the parent said something wrong). */
int rf_child_main(int descriptor);

#endif
