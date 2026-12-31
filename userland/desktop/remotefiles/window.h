/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window of Remote Files: the servers the user keeps, seen and worked
 * without a terminal (docs/architecture/remote-files.md).
 */

#ifndef REMOTEFILES_WINDOW_H
#define REMOTEFILES_WINDOW_H

int rf_window_main(void);	/* the exit status; -1: there is no desktop to show a window on */

#endif
