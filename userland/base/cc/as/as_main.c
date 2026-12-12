/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The as program: reads the inputs (with a line marker at each file
 * boundary), assembles them as one text and writes the object.  No output
 * is written after an error.  Exit status: 0, 1 for an assembly or I/O
 * error, 2 for a usage error.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"

/*
 * The parsed command line of the as program.
 */
struct as_options {
	const char *output;
	const struct zc_target *target;
	struct zc_vec inputs;		/* const char * */
	int warnings_suppressed;
	int fatal_warnings;
};

ZC_STUB_STATIC static int as_parse_arguments(int argc, char **argv, struct as_options *options, struct zc_diag *diag);
ZC_STUB_STATIC static int as_read_inputs(const struct as_options *options, struct zc_buf *text, struct zc_diag *diag);
ZC_STUB_STATIC static void as_usage(FILE *stream);

/*
 * Runs the as program: the command line as main receives it, the exit status as main returns it (0, 1 for an assembly or I/O error, 2 for a usage error).
 */
int
as_main(
	int argc,
	char **argv)
{
	ZC_UNUSED_PARAMETER(argc);
	ZC_UNUSED_PARAMETER(argv);

	ZC_STUB();
	return 0;
}

/*
 * Runs the as program.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Assembles as the command line says. */
	status = as_main(argc, argv);

	/* Reports the program's exit status. */
	return status;
}

/* Reads the as program's options and operands; 0, or 2 for a usage error. */
ZC_STUB_STATIC static int
as_parse_arguments(
	int argc,
	char **argv,
	struct as_options *options,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(argc);
	ZC_UNUSED_PARAMETER(argv);
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Reads the inputs into one text with line markers between files. */
ZC_STUB_STATIC static int
as_read_inputs(
	const struct as_options *options,
	struct zc_buf *text,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Prints the as program's usage. */
ZC_STUB_STATIC static void
as_usage(
	FILE *stream)
{
	ZC_UNUSED_PARAMETER(stream);

	ZC_STUB();
}
