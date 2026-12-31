/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of the script groups of CSS Typed OM: "typed-om"
 * (bind/surface-js/typed-om.js), the numeric values, "typed-om-style"
 * (bind/surface-js/typed-om-style.js), the keywords and the unparsed values,
 * "typed-om-reify" (bind/surface-js/typed-om-reify.js), the values made
 * from a property's text, and "typed-om-map" (bind/surface-js/typed-om-map.js),
 * the maps of declarations.  The scripts hold the types, their arithmetic and
 * their serialization; they take from here the short form of a number that a
 * value's text shows, the serialization of an identifier, and what the style
 * engine says of a property and a value.
 */

#include "bind/internal.h"
#include "bind/surface.h"
#include "css/css.h"
#include "css/internal.h"
#include "js/builtin.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The properties whose value is a list separated by commas, which parseAll() gives an item of each. */
static const char *const typed_om_list_properties[] = {
	"animation-composition", "animation-delay", "animation-direction", "animation-duration",
	"animation-fill-mode", "animation-iteration-count", "animation-name", "animation-play-state",
	"animation-timeline", "animation-timing-function",
	"background-attachment", "background-blend-mode", "background-clip", "background-image",
	"background-origin", "background-size",
	"transition-behavior", "transition-delay", "transition-duration", "transition-timing-function"
};

/* The shorthands that the inline style keeps whole, which its table of shorthands does not have. */
static const char *const typed_om_kept_shorthands[] = {
	"-webkit-mask", "-webkit-text-stroke", "animation", "background", "background-position", "border-image", "font",
	"font-variant", "marker", "mask", "mask-position", "transition"
};

static int typed_om_number(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_ident(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_parse_property(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_is_color(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_takes_number(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_url_text(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_inline_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_inline_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_inline_remove(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_inline_names(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_rule_style_map(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_computed_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_computed_names(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int typed_om_animated(struct vm_realm *realm, struct dom_element *element, vm_value wrapper, struct vm_string *name, vm_value *result);
static int typed_om_element(vm_value value, struct dom_element **element);
static int typed_om_name(struct vm_realm *realm, vm_value value, struct vm_string **name);
static int typed_om_write_url(const struct css_token *tokens, size_t count, struct wb_units *out, int *found);
static int typed_om_write_quoted(const uint16_t *units, size_t length, struct wb_units *out);
static int typed_om_property(struct vm_realm *realm, struct wb_units *name, const struct wb_units *value, vm_value *result);
static int typed_om_known_property(const struct wb_units *name);
static int typed_om_breaks_out(const uint16_t *units, size_t length, int *breaks);
static int typed_om_units_are(const uint16_t *units, size_t length, const char *text);
static int typed_om_is_space(uint16_t unit);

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

/* The natives the script of the values made from a property's text has besides the common ones.  Constant for the life of the program. */
const struct bind_group_native bind_typed_om_reify_natives[] = {
	{ "parseProperty", 2, typed_om_parse_property },
	{ "isColor", 1, typed_om_is_color },
	{ "takesNumber", 1, typed_om_takes_number },
	{ "urlText", 1, typed_om_url_text },
	{ NULL, 0, NULL }
};

/* The natives the maps' script has besides the common ones.  Constant for the life of the program. */
const struct bind_group_native bind_typed_om_map_natives[] = {
	{ "inlineGet", 2, typed_om_inline_get },
	{ "inlineSet", 3, typed_om_inline_set },
	{ "inlineRemove", 2, typed_om_inline_remove },
	{ "inlineNames", 1, typed_om_inline_names },
	{ "computedGet", 2, typed_om_computed_get },
	{ "computedNames", 1, typed_om_computed_names },
	{ NULL, 0, NULL }
};

/*
 * The accessor attributeStyleMap of the elements that have a style attribute:
 * the map the group "typed-om-map" keeps for the element.
 */
int
bind_typed_om_attribute_map(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	vm_value held;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an element has a style attribute. */
	if (!typed_om_element(this_value, &element)) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The element is read after the group is made. */
	mark = vm_pin_enter(realm->heap);
	held = this_value;
	vm_pin_argument(realm->heap, &held);
	status = bind_surface_group_call(realm, "StylePropertyMap", "attributeMap", &held, 1U, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the element's map. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Element.computedStyleMap(): the map the group "typed-om-map" keeps of the element's computed values, not to be written. */
int
bind_typed_om_computed_map(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	vm_value held;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an element has computed values. */
	if (!typed_om_element(this_value, &element)) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The element is read after the group is made. */
	mark = vm_pin_enter(realm->heap);
	held = this_value;
	vm_pin_argument(realm->heap, &held);
	status = bind_surface_group_call(realm, "StylePropertyMap", "computedMap", &held, 1U, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the element's map. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * CSS.px() and the other functions of the namespace CSS, one native for all: the function's row of the table has the
 * name of its unit, and the group "typed-om" makes the value.
 */
int
bind_typed_om_factory(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	vm_value arguments[2];
	uint32_t number;
	uint32_t index;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Which function is running, read before anything changes the function that runs. */
	status = bind_surface_callee(realm, &number, &index);
	if (status != 0)
		return status;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;
	member = bind_surface_entry_member(entry, index);
	if (member == NULL)
		return EINVAL;

	/* The name and the value are read after calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = js_argument(args, count, 0);
	vm_pin_local(realm->heap, &arguments[0]);
	vm_pin_argument(realm->heap, &arguments[1]);
	status = bind_string(realm, member->name, &arguments[0]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = bind_surface_group_call(realm, "CSSUnitValue", "factory", arguments, count == 0U ? 1U : 2U, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the value. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Gives the prelude its natives: a style rule's styleMap, and a computed value before the layout. */
int
bind_typed_om_install(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	vm_value held;
	size_t mark;
	int status;

	/* The natives object is read after the function is made. */
	mark = vm_pin_enter(realm->heap);
	held = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &held);
	status = js_builtin_function(realm, "ruleStyleMap", 2, typed_om_rule_style_map, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(held), "ruleStyleMap", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "computedGet", 2, typed_om_computed_get, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(held), "computedGet", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the prelude has them. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* CSS.registerProperty: the function the prelude keeps in the window, called with the arguments as they are. */
int
bind_css_register_property(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A window whose prelude has not kept it has none. */
	window = bind_window_of(realm);
	if (window == NULL || window->css_register_property == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}
	status = vm_call(realm, vm_value_cell(window->css_register_property), VM_VALUE_UNDEFINED, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the property is registered. */
	return 0;
}

/* CSS.highlights: the getter the prelude keeps in the window. */
int
bind_css_highlights(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window whose prelude has not kept it has none. */
	window = bind_window_of(realm);
	if (window == NULL || window->css_highlights == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}
	status = vm_call(realm, vm_value_cell(window->css_highlights), VM_VALUE_UNDEFINED, NULL, 0U, result);
	if (status != 0)
		return status;

	/* Succeeded: the registry. */
	return 0;
}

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

/*
 * parseProperty(name, text): what CSSStyleValue.parse needs to know of a
 * property and a value.  An object with the name as the style engine keeps
 * it, whether it is a custom property, a list property or a shorthand, and
 * the value without the whitespace around it; 0 for a name that is no
 * property, and 1 for a value the property does not take.
 */
static int
typed_om_parse_property(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units name;
	struct wb_units value;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The name and the value, as their units. */
	wb_units_init(&name);
	wb_units_init(&value);
	status = bind_value_to_units(realm, js_argument(args, count, 0), &name);
	if (status == 0)
		status = bind_value_to_units(realm, js_argument(args, count, 1), &value);
	if (status == 0)
		status = typed_om_property(realm, &name, &value, result);
	wb_units_release(&value);
	wb_units_release(&name);
	if (status != 0)
		return status;

	/* Succeeded: the answer is in *result. */
	return 0;
}

/* isColor(text): whether a text is a color of its own, which currentcolor is not. */
static int
typed_om_is_color(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct css_token *tokens;
	struct wb_arena arena;
	struct wb_units units;
	uint32_t color;
	size_t token_count;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The script passes one string. */
	wb_units_init(&units);
	status = bind_value_to_units(realm, js_argument(args, count, 0), &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* Its tokens, without the end-of-file token, read as a color. */
	wb_arena_init(&arena, 0);
	color = 0;
	error = css_tokenize(&arena, units.data, units.length, &tokens, &token_count);
	if (error == 0 && token_count > 0)
		error = css_parse_color(tokens, token_count - 1U, &color);
	wb_arena_release(&arena);
	wb_units_release(&units);
	if (error == ENOMEM)
		return error;

	/* Succeeded: currentcolor is reported as 1, which no other color is. */
	*result = vm_value_boolean(error == 0 && color != 0x00000001U);
	return 0;
}

/* takesNumber(name): whether the property takes a plain number, so that 0 stays a number. */
static int
typed_om_takes_number(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const char *const numbers[] = { "1", "1.5" };
	struct vm_string *name;
	vm_value held_name;
	vm_value held_number;
	size_t mark;
	size_t index;
	int valid;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &held_name);
	vm_pin_local(realm->heap, &held_number);
	held_name = js_argument(args, count, 0);
	if (!vm_value_is_string(held_name))
		return vm_pin_return(realm->heap, mark, EINVAL);

	/* A number the property takes, whole or with a fraction. */
	valid = 0;
	for (index = 0; !valid && index < sizeof(numbers) / sizeof(numbers[0]); index++) {
		status = bind_string(realm, numbers[index], &held_number);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		name = (struct vm_string *)(void *)vm_value_as_cell(held_name);
		status = bind_style_valid(realm, name, (const struct vm_string *)(void *)vm_value_as_cell(held_number), &valid);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the answer. */
	*result = vm_value_boolean(valid);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * urlText(text): the text of a CSSImageValue, url("...") with the address as
 * the value has it, when the whole value is one url(); otherwise null.
 */
static int
typed_om_url_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct css_token *tokens;
	struct wb_arena arena;
	struct wb_units units;
	struct wb_units out;
	size_t token_count;
	int found;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The script passes one string. */
	wb_units_init(&units);
	wb_units_init(&out);
	wb_arena_init(&arena, 0);
	found = 0;
	status = bind_value_to_units(realm, js_argument(args, count, 0), &units);
	if (status == 0)
		status = css_tokenize(&arena, units.data, units.length, &tokens, &token_count);
	if (status == 0 && token_count > 0)
		status = typed_om_write_url(tokens, token_count - 1U, &out, &found);
	wb_arena_release(&arena);
	wb_units_release(&units);
	if (status == 0 && found)
		status = bind_units(realm, out.data, out.length, result);
	wb_units_release(&out);
	if (status != 0)
		return status;

	/* Succeeded: the text, or null. */
	if (!found)
		*result = VM_VALUE_NULL;
	return 0;
}

/*
 * Writes url("...") for tokens that are one url(): an unquoted URL token, or
 * the url function with one string.  *found tells whether they are.  Returns
 * 0 or ENOMEM.
 */
static int
typed_om_write_url(
	const struct css_token *tokens,
	size_t count,
	struct wb_units *out,
	int *found)
{
	static const uint16_t open[] = { 'u', 'r', 'l', '(' };
	static const uint16_t close = ')';
	const struct css_token *address;
	size_t at;
	int function;
	int status;

	/* The address of one url(), with whitespace only around it. */
	*found = 0;
	address = NULL;
	function = 0;
	if (count >= 3U && tokens[0].type == CSS_TOKEN_FUNCTION)
		function = typed_om_units_are(tokens[0].text, tokens[0].length, "url");
	if (count == 1U && tokens[0].type == CSS_TOKEN_URL) {
		address = &tokens[0];
	} else if (function) {
		at = 1;
		while (at < count && tokens[at].type == CSS_TOKEN_WHITESPACE)
			at++;
		if (at < count && tokens[at].type == CSS_TOKEN_STRING) {
			address = &tokens[at];
			at++;
			while (at < count && tokens[at].type == CSS_TOKEN_WHITESPACE)
				at++;
			if (at != count - 1U || tokens[at].type != CSS_TOKEN_CLOSE_PAREN)
				address = NULL;
		}
	}
	if (address == NULL)
		return 0;

	/* url( the quoted address ). */
	status = wb_units_append(out, open, sizeof(open) / sizeof(open[0]));
	if (status == 0)
		status = typed_om_write_quoted(address->text, address->length, out);
	if (status == 0)
		status = wb_units_append(out, &close, 1);
	if (status != 0)
		return status;

	/* Succeeded: the text is in out. */
	*found = 1;
	return 0;
}

/* Writes a string as CSSOM serializes one, between double quotes.  Returns 0 or ENOMEM. */
static int
typed_om_write_quoted(
	const uint16_t *units,
	size_t length,
	struct wb_units *out)
{
	static const uint16_t quote = '"';
	static const uint16_t backslash = '\\';
	static const uint16_t replacement = 0xfffdU;
	char escaped[16];
	uint16_t unit;
	size_t index;
	size_t at;
	int status;

	/* Each unit, escaped where a string needs it. */
	status = wb_units_append(out, &quote, 1);
	for (index = 0; status == 0 && index < length; index++) {
		unit = units[index];
		if (unit == 0U) {
			status = wb_units_append(out, &replacement, 1);
		} else if (unit <= 0x1fU || unit == 0x7fU) {
			snprintf(escaped, sizeof(escaped), "\\%x ", (unsigned)unit);
			for (at = 0; status == 0 && escaped[at] != '\0'; at++) {
				unit = (uint16_t)escaped[at];
				status = wb_units_append(out, &unit, 1);
			}
		} else {
			if (unit == '"' || unit == '\\')
				status = wb_units_append(out, &backslash, 1);
			if (status == 0)
				status = wb_units_append(out, &unit, 1);
		}
	}
	if (status == 0)
		status = wb_units_append(out, &quote, 1);
	if (status != 0)
		return status;

	/* Succeeded: the string is written. */
	return 0;
}

/* inlineGet(element, name): a property's value in the element's declarations, or undefined. */
static int
typed_om_inline_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *name;
	vm_value held_name;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The script passes an element and a name. */
	if (!typed_om_element(js_argument(args, count, 0), &element))
		return EINVAL;

	/* The name is read after the declarations are, which may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &held_name);
	status = typed_om_name(realm, js_argument(args, count, 1), &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	held_name = vm_value_cell(&name->cell);
	status = bind_style_declared_text(realm, element, name, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the value, or undefined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* inlineSet(element, name, value): declares a property of the element's style, without a priority. */
static int
typed_om_inline_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *name;
	struct vm_string *text;
	vm_value held_name;
	vm_value held_text;
	vm_value value;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The script passes an element, a name and the value's text. */
	value = js_argument(args, count, 2);
	if (!typed_om_element(js_argument(args, count, 0), &element) || !vm_value_is_string(value))
		return EINVAL;

	/* The name and the value are read after the write starts, which may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);
	vm_pin_local(realm->heap, &held_name);
	vm_pin_local(realm->heap, &held_text);
	status = typed_om_name(realm, js_argument(args, count, 1), &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	held_name = vm_value_cell(&name->cell);

	/* The write keeps the text's address, so it takes a copy that is never moved. */
	text = vm_string_fix(realm->heap, value);
	if (text == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	held_text = vm_value_cell(&text->cell);
	status = bind_style_put(realm, element, name, text);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the property is declared. */
	*result = VM_VALUE_UNDEFINED;
	return vm_pin_return(realm->heap, mark, 0);
}

/* inlineRemove(element, name): takes a property's declarations off the element's style. */
static int
typed_om_inline_remove(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *name;
	vm_value held_name;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The script passes an element and a name. */
	if (!typed_om_element(js_argument(args, count, 0), &element))
		return EINVAL;

	/* The name is read after the removal starts, which may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &held_name);
	status = typed_om_name(realm, js_argument(args, count, 1), &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	held_name = vm_value_cell(&name->cell);
	status = bind_style_take_off(realm, element, name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the property is gone. */
	*result = VM_VALUE_UNDEFINED;
	return vm_pin_return(realm->heap, mark, 0);
}

/* inlineNames(element): the names of the element's declarations, in their order. */
static int
typed_om_inline_names(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The script passes an element. */
	if (!typed_om_element(js_argument(args, count, 0), &element))
		return EINVAL;
	status = bind_style_names(realm, element, result);
	if (status != 0)
		return status;

	/* Succeeded: the names. */
	return 0;
}

/*
 * computedGet(element, name): a property's computed value, or its animated one while an animation or a transition
 * gives it, or undefined.
 */
static int
typed_om_computed_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *name;
	vm_value wrapper;
	vm_value held_name;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The script passes an element and a name. */
	wrapper = js_argument(args, count, 0);
	if (!typed_om_element(wrapper, &element))
		return EINVAL;

	/* The element's object and the name are read after calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &wrapper);
	vm_pin_local(realm->heap, &held_name);
	status = typed_om_name(realm, js_argument(args, count, 1), &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	held_name = vm_value_cell(&name->cell);
	status = bind_computed_declared(realm, element, name, 1, result);
	if (status != 0 || *result == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, status);

	/* A value the page's scripts animate is seen only by the prelude. */
	name = (struct vm_string *)(void *)vm_value_as_cell(held_name);
	status = typed_om_animated(realm, element, wrapper, name, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the value. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* computedNames(element): the names the element's computed style lists. */
static int
typed_om_computed_names(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The script passes an element. */
	if (!typed_om_element(js_argument(args, count, 0), &element))
		return EINVAL;
	status = bind_computed_names(realm, element, result);
	if (status != 0)
		return status;

	/* Succeeded: the names. */
	return 0;
}

/*
 * Puts into *result the value the prelude gives a property that an animation or a transition changes, when it
 * differs from the resolved value without it; *result keeps the computed value else.
 */
static int
typed_om_animated(
	struct vm_realm *realm,
	struct dom_element *element,
	vm_value wrapper,
	struct vm_string *name,
	vm_value *result)
{
	struct bind_window *window;
	vm_value arguments[4];
	vm_value held_name;
	vm_value function;
	vm_value known;
	vm_value animated;
	vm_value resolved;
	size_t mark;
	int status;

	/* The window of the element's document, whose prelude knows the animations. */
	window = element->node.document->view;
	if (window == NULL || window->css_animated_value == NULL)
		return 0;

	/* What is read after calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = wrapper;
	arguments[1] = VM_VALUE_UNDEFINED;
	arguments[2] = VM_VALUE_UNDEFINED;
	arguments[3] = VM_VALUE_UNDEFINED;
	vm_pin_argument(realm->heap, &arguments[0]);
	vm_pin_local(realm->heap, &arguments[1]);
	vm_pin_local(realm->heap, &arguments[3]);
	vm_pin_local(realm->heap, &held_name);
	vm_pin_local(realm->heap, &function);
	vm_pin_local(realm->heap, &animated);
	vm_pin_local(realm->heap, &resolved);
	held_name = vm_value_cell(&name->cell);
	arguments[1] = held_name;

	/* Only the names the prelude animates. */
	known = VM_VALUE_UNDEFINED;
	status = vm_object_get(realm->heap, vm_object_of(vm_value_cell(window->css_animated_keys)), held_name, &known);
	if (status != 0 || known == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, status);

	/* The declaration the prelude's function reads the unanimated values from. */
	status = bind_get_computed_style(realm, VM_VALUE_UNDEFINED, arguments, 1U, &arguments[3]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	function = vm_value_cell(window->css_animated_value);
	status = vm_call(realm, function, VM_VALUE_UNDEFINED, arguments, 4U, &animated);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The same text as the resolved value is no animation. */
	name = (struct vm_string *)(void *)vm_value_as_cell(held_name);
	status = bind_computed_declared(realm, element, name, 0, &resolved);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (vm_value_is_string(animated) && vm_value_is_string(resolved) &&
	    !vm_string_equal((const struct vm_string *)vm_value_as_cell(animated), (const struct vm_string *)vm_value_as_cell(resolved)))
		*result = animated;

	/* Succeeded: the value to report. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* ruleStyleMap(rule, scratchOf): the map the group "typed-om-map" keeps for a style rule. */
static int
typed_om_rule_style_map(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value given[2];
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The rule and the function are read after the group is made. */
	mark = vm_pin_enter(realm->heap);
	given[0] = js_argument(args, count, 0);
	given[1] = js_argument(args, count, 1);
	vm_pin_argument(realm->heap, &given[0]);
	vm_pin_argument(realm->heap, &given[1]);
	status = bind_surface_group_call(realm, "StylePropertyMap", "ruleMap", given, 2U, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the rule's map. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Tells whether a value is an element, and which. */
static int
typed_om_element(
	vm_value value,
	struct dom_element **element)
{
	struct dom_node *node;

	/* A node that is an element. */
	node = bind_node_of(value);
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;

	/* Succeeded: the element. */
	*element = (struct dom_element *)node;
	return 1;
}

/* Reports a property's name, as the style engine keeps it, from a string. */
static int
typed_om_name(
	struct vm_realm *realm,
	vm_value value,
	struct vm_string **name)
{
	struct wb_units units;
	int status;

	/* The name's units. */
	wb_units_init(&units);
	status = bind_value_to_units(realm, value, &units);
	if (status == 0)
		status = bind_style_property_name(realm, &units, name);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the name. */
	return 0;
}

/* Makes parseProperty's answer for a name and a value; the name's units are changed to its standard spelling. */
static int
typed_om_property(
	struct vm_realm *realm,
	struct wb_units *name,
	const struct wb_units *value,
	vm_value *result)
{
	struct vm_string *atom;
	vm_value held_name;
	vm_value held_text;
	vm_value held_object;
	size_t mark;
	size_t start;
	size_t end;
	int custom;
	int known;
	int breaks;
	int valid;
	int list;
	int shorthand;
	int status;
	size_t index;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &held_name);
	vm_pin_local(realm->heap, &held_text);
	vm_pin_local(realm->heap, &held_object);

	/* The name as the style engine keeps it: a custom property's, or one the engine knows. */
	status = bind_style_property_name(realm, name, &atom);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	held_name = vm_value_cell(&atom->cell);
	custom = name->length >= 3U && name->data[0] == '-' && name->data[1] == '-';
	known = custom || typed_om_known_property(name);
	if (!known) {
		*result = vm_value_int32(0);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The value without the whitespace around it, which must not be empty nor end the declaration. */
	start = 0;
	end = value->length;
	while (start < end && typed_om_is_space(value->data[start]))
		start++;
	while (end > start && typed_om_is_space(value->data[end - 1U]))
		end--;
	breaks = start == end;
	if (!breaks) {
		status = typed_om_breaks_out(value->data + start, end - start, &breaks);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	if (breaks) {
		*result = vm_value_int32(1);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Whether the property takes the value. */
	status = bind_units(realm, value->data + start, end - start, &held_text);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	atom = (struct vm_string *)(void *)vm_value_as_cell(held_name);
	status = bind_style_valid(realm, atom, (const struct vm_string *)(void *)vm_value_as_cell(held_text), &valid);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!valid) {
		*result = vm_value_int32(1);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* A shorthand, or a list property. */
	atom = (struct vm_string *)(void *)vm_value_as_cell(held_name);
	shorthand = !custom && bind_style_is_shorthand(atom);
	for (index = 0; !custom && !shorthand && index < sizeof(typed_om_kept_shorthands) / sizeof(typed_om_kept_shorthands[0]); index++)
		shorthand = typed_om_units_are(name->data, name->length, typed_om_kept_shorthands[index]);
	list = 0;
	for (index = 0; !list && index < sizeof(typed_om_list_properties) / sizeof(typed_om_list_properties[0]); index++)
		list = typed_om_units_are(name->data, name->length, typed_om_list_properties[index]);

	/* The answer: an object with no prototype, which only the script sees. */
	held_object = vm_value_cell(vm_object_create(realm->heap, NULL));
	if (held_object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = js_builtin_value(realm, vm_object_of(held_object), "name", held_name, VM_PROPERTY_DEFAULT);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(held_object), "text", held_text, VM_PROPERTY_DEFAULT);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(held_object), "custom", vm_value_boolean(custom), VM_PROPERTY_DEFAULT);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(held_object), "list", vm_value_boolean(list), VM_PROPERTY_DEFAULT);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(held_object), "shorthand", vm_value_boolean(shorthand), VM_PROPERTY_DEFAULT);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the answer. */
	*result = held_object;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Tells whether the style engine knows a property by this name. */
static int
typed_om_known_property(
	const struct wb_units *name)
{
	const char *known;
	size_t index;

	/* Each name the engine knows. */
	for (index = 0;; index++) {
		known = css_property_name(index);
		if (known == NULL)
			break;
		if (typed_om_units_are(name->data, name->length, known))
			return 1;
	}

	/* Succeeded: it is none. */
	return 0;
}

/*
 * Tells whether a value's text would leave its declaration: it has a ";" or
 * "!important" outside every bracket, or it is not read at all.  Returns 0
 * or ENOMEM.
 */
static int
typed_om_breaks_out(
	const uint16_t *units,
	size_t length,
	int *breaks)
{
	struct css_token *tokens;
	struct wb_arena arena;
	size_t count;
	size_t index;
	size_t next;
	size_t depth;
	int type;
	int status;

	/* The value's tokens. */
	*breaks = 0;
	wb_arena_init(&arena, 0);
	status = css_tokenize(&arena, units, length, &tokens, &count);
	if (status != 0) {
		wb_arena_release(&arena);
		if (status == ENOMEM)
			return status;
		*breaks = 1;
		return 0;
	}

	/* Each token outside every bracket. */
	depth = 0;
	for (index = 0; !*breaks && index < count; index++) {
		type = tokens[index].type;
		if (type == CSS_TOKEN_FUNCTION || type == CSS_TOKEN_OPEN_PAREN || type == CSS_TOKEN_OPEN_SQUARE || type == CSS_TOKEN_OPEN_CURLY) {
			depth++;
		} else if (type == CSS_TOKEN_CLOSE_PAREN || type == CSS_TOKEN_CLOSE_SQUARE || type == CSS_TOKEN_CLOSE_CURLY) {
			if (depth > 0)
				depth--;
		} else if (depth == 0 && type == CSS_TOKEN_SEMICOLON) {
			*breaks = 1;
		} else if (depth == 0 && type == CSS_TOKEN_DELIM && tokens[index].delim == '!') {
			for (next = index + 1U; next < count && tokens[next].type == CSS_TOKEN_WHITESPACE; next++)
				continue;
			if (next < count && tokens[next].type == CSS_TOKEN_IDENT)
				*breaks = typed_om_units_are(tokens[next].text, tokens[next].length, "important");
		}
	}
	wb_arena_release(&arena);

	/* Succeeded: the answer is in *breaks. */
	return 0;
}

/* Tells whether units spell an ASCII text, letters in any case. */
static int
typed_om_units_are(
	const uint16_t *units,
	size_t length,
	const char *text)
{
	size_t index;
	uint16_t unit;

	/* The same length, and each unit the same letter. */
	if (length != strlen(text))
		return 0;
	for (index = 0; index < length; index++) {
		unit = units[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + 0x20U);
		if (unit != (uint16_t)(unsigned char)text[index])
			return 0;
	}

	/* Succeeded: they are the same. */
	return 1;
}

/* Tells whether a unit is CSS whitespace. */
static int
typed_om_is_space(
	uint16_t unit)
{
	/* The characters the tokenizer reads as whitespace. */
	return unit == ' ' || unit == '\t' || unit == '\n' || unit == '\r' || unit == '\f';
}
