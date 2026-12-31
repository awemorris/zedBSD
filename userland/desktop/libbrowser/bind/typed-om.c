/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of the script groups of CSS Typed OM: "typed-om"
 * (bind/surface-js/typed-om.js), the numeric values, and "typed-om-style"
 * (bind/surface-js/typed-om-style.js), the keywords and the unparsed values.
 * The scripts hold the types, their arithmetic and their serialization; they
 * take from here the short form of a number that a value's text shows and the
 * serialization of an identifier.
 */

#include "bind/internal.h"
#include "css/css.h"
#include "js/builtin.h"

#include <errno.h>
#include <stdio.h>

static int typed_om_number(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_ident(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The natives the values' script has besides the common ones.  Constant for the life of the program. */
const struct bind_group_native bind_typed_om_natives[] = {
	{ "number", 1, typed_om_number },
	{ NULL, 0, NULL }
};

/* The natives the keywords' script has besides the common ones.  Constant for the life of the program. */
const struct bind_group_native bind_typed_om_style_natives[] = {
	{ "ident", 1, typed_om_ident },
	{ NULL, 0, NULL }
};

/*
 * number(value): a finite number with six significant digits, as a value's
 * text shows it ("0.333333", "1.23457e+06", "1e-07"; -0 is "0").  The
 * program keeps the "C" locale, so the decimal point is ".".
 */
static int
typed_om_number(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	char text[32];
	vm_value given;
	double value;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The script passes one number. */
	given = js_argument(args, count, 0);
	if (!vm_value_is_number(given))
		return EINVAL;
	value = vm_value_as_number(given);

	/* Adding zero turns -0 into 0, which %g would write as "-0". */
	value += 0.0;
	snprintf(text, sizeof(text), "%g", value);
	error = bind_string(realm, text, result);
	if (error != 0)
		return error;

	/* Succeeded: the number's text. */
	return 0;
}

/* ident(text): an identifier's serialization, as CSS.escape writes it. */
static int
typed_om_ident(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	vm_value given;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The script passes one string. */
	given = js_argument(args, count, 0);
	if (!vm_value_is_string(given))
		return EINVAL;

	/* Its serialization, collected apart and then made a string. */
	wb_units_init(&units);
	error = css_serialize_ident((const struct vm_string *)vm_value_as_cell(given), &units);
	if (error == 0)
		error = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the serialization. */
	return 0;
}
