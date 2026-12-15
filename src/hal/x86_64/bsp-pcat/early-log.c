/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copy of what the PC/AT early console printed.
 */

#include "early-log.h"

/*
 * Adds one character to the copy.
 */
void
pcat_early_log_put(
	struct pcat_early_log *log,
	int character)
{
	/* Ignores a missing copy. */
	if (log == NULL)
		return;

	/* A NUL would end the text for the reader. */
	if (character == 0)
		return;

	/* Counts the character when the copy is full, with a bound on the count. */
	if (log->used >= PCAT_EARLY_LOG_BYTES) {
		if (log->lost != UINT32_MAX)
			log->lost++;
		return;
	}

	/* Keeps the character, and the NUL after it. */
	log->text[log->used] = (char)character;
	log->used++;
	log->text[log->used] = '\0';
}
