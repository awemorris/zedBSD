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

static void diag_emit(struct zc_diag *diag, const struct zc_loc *loc, const char *kind, const char *format, va_list arguments);

/*
 * Initializes a diagnostic sink.
 */
void
zc_diag_init(
	struct zc_diag *diag,
	const char *program,
	FILE *stream)
{
	/* The program name is printed when no location is known, so it must exist. */
	if (program == NULL)
		zc_internal_error(__FILE__, __LINE__, "diagnostic program name is NULL");

	/* Sends the messages to stderr unless the caller chose another stream. */
	diag->program = program;
	diag->stream = stream;
	if (stream == NULL)
		diag->stream = stderr;

	/* Starts with nothing counted and no switch set. */
	diag->error_count = 0;
	diag->warning_count = 0;
	diag->warnings_are_errors = 0;
	diag->warnings_suppressed = 0;
	diag->notes_dropped = 0;
	diag->muted = 0;

	/* Remembers the name for messages written where no sink is at hand. */
	zc_diag_last_program = program;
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
	va_list arguments;

	/* Writes the line, reading the caller's arguments once; a muted sink writes nothing. */
	if (!diag->muted) {
		va_start(arguments, format);
		diag_emit(diag, loc, "error", format, arguments);
		va_end(arguments);
	}

	/* The driver turns this count into the exit status. */
	diag->error_count++;

	/* The notes after it add to it. */
	diag->notes_dropped = 0;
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
	va_list arguments;
	const char *kind;

	/* A suppressed warning is neither written nor counted, and takes its notes with it. */
	if (diag->warnings_suppressed) {
		diag->notes_dropped = 1;
		return;
	}
	diag->notes_dropped = 0;

	/* Under -Werror a warning is written and counted as an error. */
	kind = "warning";
	if (diag->warnings_are_errors)
		kind = "error";

	/* Writes the line, reading the caller's arguments once; a muted sink writes nothing. */
	if (!diag->muted) {
		va_start(arguments, format);
		diag_emit(diag, loc, kind, format, arguments);
		va_end(arguments);
	}

	/* Counts it as what it was written as. */
	if (diag->warnings_are_errors)
		diag->error_count++;
	else
		diag->warning_count++;
}

/*
 * Writes one note that adds to the message just written; not counted.
 */
void
zc_note(
	struct zc_diag *diag,
	const struct zc_loc *loc,
	const char *format,
	...)
{
	va_list arguments;

	/* A note says nothing without the warning it adds to. */
	if (diag->notes_dropped)
		return;

	/* Writes the line, reading the caller's arguments once; a note is not counted, and a muted sink writes nothing. */
	if (!diag->muted) {
		va_start(arguments, format);
		diag_emit(diag, loc, "note", format, arguments);
		va_end(arguments);
	}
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
	/* Falls back to "cc" before any sink was initialized. */
	if (zc_diag_last_program == NULL)
		return "cc";

	/* Succeeded: the name the last sink was initialized with. */
	return zc_diag_last_program;
}

/* Writes one message line. */
static void
diag_emit(
	struct zc_diag *diag,
	const struct zc_loc *loc,
	const char *kind,
	const char *format,
	va_list arguments)
{
	FILE *stream;

	/* Writes the part of the line that names where the message points. */
	stream = diag->stream;
	if (loc == NULL || loc->file == NULL) {
		/* No position is known: the program name stands in for it. */
		fprintf(stream, "%s: %s: ", diag->program, kind);
	} else if (loc->line == 0) {
		/* Only the file is known. */
		fprintf(stream, "%s: %s: ", loc->file, kind);
	} else if (loc->column == 0) {
		/* The file and line are known. */
		fprintf(stream, "%s:%lu: %s: ", loc->file, loc->line, kind);
	} else {
		/* The whole position is known. */
		fprintf(stream, "%s:%lu:%lu: %s: ", loc->file, loc->line, loc->column, kind);
	}

	/* Writes the message itself, whatever its length, and ends the line. */
	vfprintf(stream, format, arguments);
	fputc('\n', stream);
}
