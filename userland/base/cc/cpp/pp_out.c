/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text output of preprocessing (cc -E, cpp, and .S files on their way
 * to the assembler).
 *
 * Tokens are written with one space where the source had white space, a
 * space where two tokens would otherwise join into a different one, and a
 * line marker "# line "file" flag" when the file changes or more than a few
 * lines were skipped, so that later diagnostics keep the source positions.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "cpp/pp.h"

ZC_STUB_STATIC static void start_line(struct pp_state *pp, struct zc_buf *out, const struct pp_token *token, int line_markers, const char **file, unsigned long *line, unsigned *depth, int *at_line_start);
ZC_STUB_STATIC static void write_marker(struct zc_buf *out, unsigned long line, const char *file, int flag);
ZC_STUB_STATIC static int needs_separator(struct pp_state *pp, const struct pp_token *previous, const struct pp_token *next);

/*
 * Writes the run's tokens as text to out (-E and .S), until the end.
 */
int
pp_write_text(
	struct pp_state *pp,
	int line_markers,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(line_markers);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return -1;
}

/* Starts an output line for a token, with a line marker or newlines as needed. */
ZC_STUB_STATIC static void
start_line(
	struct pp_state *pp,
	struct zc_buf *out,
	const struct pp_token *token,
	int line_markers,
	const char **file,
	unsigned long *line,
	unsigned *depth,
	int *at_line_start)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(token);
	ZC_UNUSED_PARAMETER(line_markers);
	ZC_UNUSED_PARAMETER(file);
	ZC_UNUSED_PARAMETER(line);
	ZC_UNUSED_PARAMETER(depth);
	ZC_UNUSED_PARAMETER(at_line_start);

	ZC_STUB();
}

/* Writes one line marker. */
ZC_STUB_STATIC static void
write_marker(
	struct zc_buf *out,
	unsigned long line,
	const char *file,
	int flag)
{
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(line);
	ZC_UNUSED_PARAMETER(file);
	ZC_UNUSED_PARAMETER(flag);

	ZC_STUB();
}

/* Tells whether a space must separate two tokens so they do not join. */
ZC_STUB_STATIC static int
needs_separator(
	struct pp_state *pp,
	const struct pp_token *previous,
	const struct pp_token *next)
{
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(previous);
	ZC_UNUSED_PARAMETER(next);

	ZC_STUB();
	return 0;
}
