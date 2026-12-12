/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cpp program: preprocesses one input (a file or the standard input)
 * to one output, with the options of the traditional cpp command.
 *
 * Exit status: 0, 1 when a diagnostic was an error (the output is still
 * written), 2 for a usage error.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

ZC_STUB_STATIC static int parse_arguments(int argc, char **argv, struct pp_options *options, const char **input, const char **output, int *line_markers, struct zc_diag *diag);
ZC_STUB_STATIC static void usage(void);
ZC_STUB_STATIC static int read_source_epoch(struct pp_options *options, struct zc_diag *diag);

/*
 * Preprocesses the input named on the command line.
 */
int
main(
	int argc,
	char **argv)
{
	ZC_UNUSED_PARAMETER(argc);
	ZC_UNUSED_PARAMETER(argv);

	ZC_STUB();
	return 2;
}

/* Reads the cpp program's options and operands; 0, or 2 for a usage error. */
ZC_STUB_STATIC static int
parse_arguments(
	int argc,
	char **argv,
	struct pp_options *options,
	const char **input,
	const char **output,
	int *line_markers,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(argc);
	ZC_UNUSED_PARAMETER(argv);
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(input);
	ZC_UNUSED_PARAMETER(output);
	ZC_UNUSED_PARAMETER(line_markers);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Prints the cpp program's usage to stderr. */
ZC_STUB_STATIC static void
usage(void)
{
	ZC_STUB();
}

/* Reads SOURCE_DATE_EPOCH into the options when it is a valid count of seconds. */
ZC_STUB_STATIC static int
read_source_epoch(
	struct pp_options *options,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}
