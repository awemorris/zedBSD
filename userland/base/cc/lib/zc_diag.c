/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Diagnostics: one line per message in the form editors and make read,
 * "file:line:column: kind: message", counted for the exit status.
 *
 * zc_internal_error is the one routine of the library that is complete in
 * the skeleton: every unwritten function stops through it.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "lib/zc.h"

/*
 * The program name of the most recent zc_diag_init, for messages written
 * where no diagnostic sink is at hand (out of memory, internal errors).
 * NULL until the first zc_diag_init; it then points at the caller's string,
 * which lives as long as the program.
 */
static const char *zc_diag_last_program;

ZC_STUB_STATIC static void diag_emit(struct zc_diag *diag, const struct zc_loc *loc, const char *kind, const char *format, va_list arguments);

/*
 * Initializes a diagnostic sink.
 */
void
zc_diag_init(
	struct zc_diag *diag,
	const char *program,
	FILE *stream)
{
	ZC_UNUSED_PARAMETER(diag);
	ZC_UNUSED_PARAMETER(program);
	ZC_UNUSED_PARAMETER(stream);

	ZC_STUB();
}

/*
 * Writes one error message and counts it.
 */
void
zc_error(
	struct zc_diag *diag,
	const struct zc_loc *loc,
	const char *format,
	...)
{
	ZC_UNUSED_PARAMETER(diag);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(format);

	ZC_STUB();
}

/*
 * Writes one warning message and counts it.
 */
void
zc_warning(
	struct zc_diag *diag,
	const struct zc_loc *loc,
	const char *format,
	...)
{
	ZC_UNUSED_PARAMETER(diag);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(format);

	ZC_STUB();
}

/*
 * Writes one note that adds to the error just written; not counted.
 */
void
zc_note(
	struct zc_diag *diag,
	const struct zc_loc *loc,
	const char *format,
	...)
{
	ZC_UNUSED_PARAMETER(diag);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(format);

	ZC_STUB();
}

/*
 * Reports a broken internal invariant and aborts.
 */
void
zc_internal_error(
	const char *file,
	int line,
	const char *message)
{
	const char *program;

	/* Names the program as the last diagnostic sink did, or as "cc". */
	program = zc_diag_last_program;
	if (program == NULL)
		program = "cc";

	/* Writes the message where it is seen even if nothing else is flushed. */
	fprintf(stderr, "%s: internal error: %s:%d: %s\n", program, file, line, message);
	fflush(stderr);

	/* Stops at once, so that a debugger or a core shows the failing caller. */
	abort();
}

/*
 * Returns the program name of the most recent zc_diag_init, or "cc" when there was none, for messages written with no sink at hand.
 */
const char *
zc_diag_program(void)
{
	ZC_STUB();
	return NULL;
}

/* Writes one message line. */
ZC_STUB_STATIC static void
diag_emit(
	struct zc_diag *diag,
	const struct zc_loc *loc,
	const char *kind,
	const char *format,
	va_list arguments)
{
	ZC_UNUSED_PARAMETER(diag);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(format);
	ZC_UNUSED_PARAMETER(arguments);

	ZC_STUB();
}
