/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The command line of cc and c89: the POSIX options, the traditional cc
 * options the tree's makefiles use, and operands in their order.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "driver/ccd.h"

ZC_STUB_STATIC static int option_argument(int argc, char **argv, int *index, const char *option, const char **value, struct zc_diag *diag);
ZC_STUB_STATIC static int parse_standard(struct ccd_options *options, const char *value, struct zc_diag *diag);
ZC_STUB_STATIC static int parse_optimize(struct ccd_options *options, const char *value, struct zc_diag *diag);
ZC_STUB_STATIC static int parse_language(struct ccd_options *options, const char *value, enum ccd_language *language, struct zc_diag *diag);
ZC_STUB_STATIC static int split_linker_words(struct ccd_options *options, const char *list);
ZC_STUB_STATIC static int accepted_and_ignored(const char *word);
ZC_STUB_STATIC static void add_operand(struct ccd_options *options, enum ccd_operand_kind kind, const char *text, enum ccd_language language);

/*
 * Initializes options for utility with the defaults: link, dynamic, -O1, C89, no sysroot given; c89 is pedantic by default.
 */
void
ccd_options_init(
	struct ccd_options *options,
	enum ccd_utility utility,
	const char *program)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(utility);
	ZC_UNUSED_PARAMETER(program);

	ZC_STUB();
}

/*
 * Frees the vectors and the arena of options.
 */
void
ccd_options_free(
	struct ccd_options *options)
{
	ZC_UNUSED_PARAMETER(options);

	ZC_STUB();
}

/*
 * Reads argv[1..] into options.
 */
int
ccd_parse_options(
	struct ccd_options *options,
	int argc,
	char **argv,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(argc);
	ZC_UNUSED_PARAMETER(argv);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/*
 * Applies the defaults that depend on other options and checks their combinations: 0, or -1 after a usage error.
 */
int
ccd_finish_options(
	struct ccd_options *options,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Attached (-Idir) or next word (-I dir) */
ZC_STUB_STATIC static int
option_argument(
	int argc,
	char **argv,
	int *index,
	const char *option,
	const char **value,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(argc);
	ZC_UNUSED_PARAMETER(argv);
	ZC_UNUSED_PARAMETER(index);
	ZC_UNUSED_PARAMETER(option);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Reads the value of -std=. */
ZC_STUB_STATIC static int
parse_standard(
	struct ccd_options *options,
	const char *value,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Reads the level of -O; every level above 0 is -O1. */
ZC_STUB_STATIC static int
parse_optimize(
	struct ccd_options *options,
	const char *value,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Reads the value of -x. */
ZC_STUB_STATIC static int
parse_language(
	struct ccd_options *options,
	const char *value,
	enum ccd_language *language,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(language);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* -Wl,a,b,c. */
ZC_STUB_STATIC static int
split_linker_words(
	struct ccd_options *options,
	const char *list)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(list);

	ZC_STUB();
	return 0;
}

/* The -f, -m, -W words of 3.2 that do nothing. */
ZC_STUB_STATIC static int
accepted_and_ignored(
	const char *word)
{
	ZC_UNUSED_PARAMETER(word);

	ZC_STUB();
	return 0;
}

/* Appends one operand in command-line order. */
ZC_STUB_STATIC static void
add_operand(
	struct ccd_options *options,
	enum ccd_operand_kind kind,
	const char *text,
	enum ccd_language language)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(language);

	ZC_STUB();
}
