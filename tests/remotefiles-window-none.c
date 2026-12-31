/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host without a desktop, for the tests of the remotefiles command: its
 * window cannot be shown.
 */

#include "userland/desktop/remotefiles/window.h"

int
rf_window_main(void)
{
	return -1;
}
