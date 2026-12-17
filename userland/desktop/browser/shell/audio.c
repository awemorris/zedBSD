/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser's sound output for the engine (shell_audio): the table of
 * <browser/browser.h> over one of libkeiland's sound streams.
 */

#include "shell/internal.h"

#include <browser/browser.h>

#include <stddef.h>

/*
 * Reports the program's sound output table.
 *
 * Not built yet: reports NULL (the engine plays silent).
 */
const struct browser_audio *
shell_audio(void)
{
	/* No table yet. */
	return NULL;
}
