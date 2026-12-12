/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The linker's options and the order of the link's stages.
 *
 * The stages run in a fixed order; the errors of one stage are all
 * collected before the link stops, and no output file is made after an
 * error.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

ZC_STUB_STATIC static int lk_stage_failed(const struct lk_ctx *ctx);
ZC_STUB_STATIC static int parse_z_word(struct lk_options *options, const char *word, struct zc_diag *diag);
ZC_STUB_STATIC static int parse_value_word(char **words, size_t count, size_t *index, const char *long_name, const char *short_name, const char **value, struct zc_diag *diag);
ZC_STUB_STATIC static char *join_runpath(const char *old_path, const char *new_path);
ZC_STUB_STATIC static int parse_stack_size(const char *text, uint64_t *size);

/*
 * Sets every option to its default for target (not NULL).
 */
void
lk_options_init(
	struct lk_options *options,
	const struct zc_target *target)
{
	/* Starts with every switch off and every string absent. */
	memset(options, 0, sizeof(*options));

	/* A position-independent executable that names the target's run-time loader, entered at _start. */
	options->target = target;
	options->kind = LK_OUTPUT_PIE;
	options->output = "a.out";
	options->interpreter = target->dynamic_linker;
	options->entry = "_start";

	/* The stack the program gets when the file does not ask for another: 1 MiB. */
	options->stack_size = 0x100000U;
}

/*
 * Reads one linker option at words[*index], with its argument word, and advances *index past what it read.
 */
int
lk_options_parse_word(
	struct lk_options *options,
	struct zc_vec *inputs,
	char **words,
	size_t count,
	size_t *index,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(inputs);
	ZC_UNUSED_PARAMETER(words);
	ZC_UNUSED_PARAMETER(count);
	ZC_UNUSED_PARAMETER(index);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/*
 * Links the inputs and writes options->output with mode 0755.
 */
int
lk_link(
	const struct lk_options *options,
	const struct lk_input *inputs,
	size_t count,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(inputs);
	ZC_UNUSED_PARAMETER(count);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Diag errors increased since errors_at_start. */
ZC_STUB_STATIC static int
lk_stage_failed(
	const struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* One -z keyword. */
ZC_STUB_STATIC static int
parse_z_word(
	struct lk_options *options,
	const char *word,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(word);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* "--x=v", "--x v", "-x v". */
ZC_STUB_STATIC static int
parse_value_word(
	char **words,
	size_t count,
	size_t *index,
	const char *long_name,
	const char *short_name,
	const char **value,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(words);
	ZC_UNUSED_PARAMETER(count);
	ZC_UNUSED_PARAMETER(index);
	ZC_UNUSED_PARAMETER(long_name);
	ZC_UNUSED_PARAMETER(short_name);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* "a" + "b" -> "a:b". */
ZC_STUB_STATIC static char *
join_runpath(
	const char *old_path,
	const char *new_path)
{
	ZC_UNUSED_PARAMETER(old_path);
	ZC_UNUSED_PARAMETER(new_path);

	ZC_STUB();
	return NULL;
}

/* Decimal or 0x hex, > 0 and at most 1 MiB, the kernel's EXEC_STACK_HARD_MAX. */
ZC_STUB_STATIC static int
parse_stack_size(
	const char *text,
	uint64_t *size)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
}
