/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ld program: the traditional linker options, -l and -L searches,
 * and one link.  Exit status: 0, 1 for a link error, 2 for a usage error.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

ZC_STUB_STATIC static int parse_arguments(int argc, char **argv, struct lk_options *options, struct zc_vec *inputs, struct zc_vec *library_dirs, struct zc_diag *diag);
ZC_STUB_STATIC static int find_library(const struct zc_vec *library_dirs, const char *name, int static_only, char **path);
ZC_STUB_STATIC static const struct zc_target *target_from_emulation(const char *emulation);
ZC_STUB_STATIC static void usage(void);

/*
 * Links the inputs named on the command line.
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

/* Reads the ld program's options and operands; 0, or 2 for a usage error. */
ZC_STUB_STATIC static int
parse_arguments(
	int argc,
	char **argv,
	struct lk_options *options,
	struct zc_vec *inputs,
	struct zc_vec *library_dirs,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(argc);
	ZC_UNUSED_PARAMETER(argv);
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(inputs);
	ZC_UNUSED_PARAMETER(library_dirs);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Malloc'd path. */
ZC_STUB_STATIC static int
find_library(
	const struct zc_vec *library_dirs,
	const char *name,
	int static_only,
	char **path)
{
	ZC_UNUSED_PARAMETER(library_dirs);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(static_only);
	ZC_UNUSED_PARAMETER(path);

	ZC_STUB();
	return 0;
}

/* Returns the target of an -m emulation name, or NULL. */
ZC_STUB_STATIC static const struct zc_target *
target_from_emulation(
	const char *emulation)
{
	ZC_UNUSED_PARAMETER(emulation);

	ZC_STUB();
	return NULL;
}

/* Prints the ld program's usage. */
ZC_STUB_STATIC static void
usage(void)
{
	ZC_STUB();
}
