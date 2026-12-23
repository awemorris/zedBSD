/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * src/libc/format.c as a whole, with two functions that reach its floating
 * conversions.
 *
 * The file is included, so the static functions of the printf core are within
 * reach.  It is compiled with the headers of zedBSD, as the library is.
 */

#include "src/libc/format.c"

#include "tests/libc-longdouble/print-hook.h"

static void hook_start(struct format_output *target, char *output, size_t size);
static int hook_finish(const struct format_output *target);

/*
 * Writes an encoding by a directive, through its parts.
 */
int
zed_print_encoding(
	char *output,
	size_t size,
	const struct zfp_format *format,
	int mode,
	struct zfp_bits bits,
	const char *directive)
{
	struct format_output target;
	struct format_spec spec;
	struct float_parts parts;
	int length;

	/* Reads the directive from after its percent sign. */
	(void)format_parse_spec(directive + 1, &spec);

	/* Takes the value apart and gives it the direction. */
	float_parts_from_bits(format, bits, &parts);
	parts.round_mode = mode;

	/* Writes it into the buffer. */
	hook_start(&target, output, size);
	emit_parts(&target, &parts, &spec, NULL, NULL);
	length = hook_finish(&target);

	/* Succeeded: the length of the whole text. */
	return length;
}

/*
 * Writes a double by a directive, through the conversion of a double.
 */
int
zed_print_double(
	char *output,
	size_t size,
	int mode,
	double value,
	const char *directive)
{
	struct format_output target;
	struct format_spec spec;
	int length;

	/* Reads the directive from after its percent sign. */
	(void)format_parse_spec(directive + 1, &spec);

	/* Writes it into the buffer. */
	hook_start(&target, output, size);
	emit_float(&target, value, spec.conversion, spec.alternate, spec.left,
		   spec.plus, spec.space, spec.zero, spec.width, spec.precision,
		   NULL, NULL, mode);
	length = hook_finish(&target);

	/* Succeeded: the length of the whole text. */
	return length;
}

/* Starts an output as format_core does. */
static void
hook_start(
	struct format_output *target,
	char *output,
	size_t size)
{
	/* Nothing is written yet. */
	memset(target, 0, sizeof(*target));
	target->buffer = output;
	target->size = size;
}

/* Puts the terminating null inside the buffer and returns the length. */
static int
hook_finish(
	const struct format_output *target)
{
	size_t terminator;

	/* The null goes after the text, or at the end of a full buffer. */
	if (target->size != 0) {
		terminator = target->size - 1U;
		if (target->length < target->size)
			terminator = target->length;
		target->buffer[terminator] = '\0';
	}

	/* A length no int can hold fails, as in format_core. */
	if (target->length > (size_t)INT_MAX)
		return -1;

	/* The length of the whole text, whatever fit. */
	return (int)target->length;
}
