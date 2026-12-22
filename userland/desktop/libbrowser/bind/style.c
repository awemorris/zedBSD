/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inline style of elements for scripts: the style
 * attribute as a CSSStyleDeclaration.
 *
 * The declaration reads and writes the element's style attribute each
 * time it is used: the attribute's text is cut into declarations (name,
 * value and !important), and a change writes them back in the form other
 * browsers serialize them ("name: value;" separated by spaces).  A value
 * is kept only when the style engine reads it (the declaration of a known
 * property with a value it takes, or a custom property), as other browsers
 * keep only what they parse.  The prototype has an accessor for each
 * property the style engine knows, by its CSS name and its camel-case
 * name (and "webkit" and "Webkit" ones for the -webkit- names).  A value
 * generally reads back as written, with selected parsed values put in
 * canonical form.  A shorthand's longhands are not split out of it.  A new
 * declaration is made each time style is read.
 */

#include "bind/internal.h"
#include "css/css.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest property name the accessors are made for, with its terminator. */
#define STYLE_NAME_MAX		64U

/*
 * What a window remembers of the style engine's answers about declarations:
 * a direct-mapped table keyed by the whole text of "name:value" (a longer
 * declaration is not remembered).  The answer depends on the text alone.
 */
#define STYLE_MEMO_ENTRIES	64U
#define STYLE_MEMO_UNITS	46U

struct style_memo_entry {
	uint16_t length;
	uint8_t valid;
	uint16_t units[STYLE_MEMO_UNITS];
};

struct style_memo {
	struct style_memo_entry entries[STYLE_MEMO_ENTRIES];
};

/*
 * The declarations of a style attribute while one is read or written:
 * three arrays of the same length, the names (lower case, but a custom
 * property's as it is), the values (trimmed, without !important) and the
 * priorities (true for !important).
 */
struct style_list {
	struct vm_object *names;
	struct vm_object *values;
	struct vm_object *priorities;
	struct vm_cell *roots[3];
	unsigned rooted;
};

/* The deepest blocks whose closing characters are told apart (deeper ones close at any). */
#define STYLE_SCAN_NEST	64U

/*
 * What the cutting of a declaration block has open at a point of its
 * text, read as the style sheet tokenizer reads it: a string (its quote),
 * a comment, and the parentheses, brackets and braces, each waiting for
 * its own closing character (closers) as the style sheet parser reads
 * them.
 */
struct style_scan {
	uint16_t quote;
	uint8_t comment;
	uint8_t line;
	uint8_t ident;
	uint8_t url;
	uint8_t hex;
	uint32_t depth;
	uint16_t closers[STYLE_SCAN_NEST];
};

/*
 * Where the end of a value has the "!important" the style sheet parser
 * reads as its priority: the "!" (bang), and how far the word after it
 * has come (state 1: after the "!", 2: in the word, 3: after it, with
 * only whitespace and comments between them and after the word).
 */
struct style_priority {
	size_t bang;
	uint8_t state;
	uint8_t matched;
};

static int style_css_text_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_css_text_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_get_property_value(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_get_property_priority(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_set_property(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_remove_property(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * The attributes of CSSStyleDeclaration; the properties' accessors are
 * added by bind_style_install.  The table is constant for the life of the
 * program.
 */
static const struct bind_attribute style_attributes[] = {
	{ "cssText", style_css_text_get, style_css_text_set },
	{ "length", style_length, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of CSSStyleDeclaration.  The table is constant for the
 * life of the program.
 */
static const struct bind_operation style_operations[] = {
	{ "item", 1, style_item },
	{ "getPropertyValue", 1, style_get_property_value },
	{ "getPropertyPriority", 1, style_get_property_priority },
	{ "setProperty", 2, style_set_property },
	{ "removeProperty", 1, style_remove_property },
	{ NULL, 0, NULL }
};

/*
 * The CSSStyleDeclaration interface (an element's style).
 */
const struct bind_interface bind_css_style_declaration_interface = {
	"CSSStyleDeclaration", BIND_NO_PARENT, 0, NULL, style_attributes, style_operations, NULL
};

static int style_element(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int style_read(struct vm_realm *realm, struct dom_element *element, struct style_list *list, int change, int *exact, vm_value *key);
static int style_parse(struct vm_realm *realm, const uint16_t *units, size_t length, struct style_list *list, int *clean);
static int style_cache_store(struct vm_realm *realm, struct dom_element *element, const struct style_list *list, vm_value key, int exact);
static int style_round_trips(const struct vm_string *text, int name);
static int style_value_close(struct vm_realm *realm, struct vm_string *value, struct vm_string **out);
static int style_parse_one(struct vm_realm *realm, const uint16_t *units, size_t start, size_t end, int open, struct style_list *list);
static int style_line_break(const uint16_t *units, size_t start, size_t end);
static int style_value_suspect(const uint16_t *units, size_t start, size_t end);
static int style_name_decode(const uint16_t *units, size_t start, size_t end, struct wb_units *out, int *ok);
static void style_trim(const uint16_t *units, size_t *start, size_t *end);
static int style_strip_important(const uint16_t *units, size_t start, size_t *end);
static int style_write(struct vm_realm *realm, struct dom_element *element, const struct style_list *list, struct vm_string **written);
static int style_serialize(struct vm_realm *realm, const struct style_list *list, int canonical, struct wb_units *units);
static int style_find(const struct style_list *list, const struct vm_string *name, uint32_t *index);
static int style_set(struct vm_realm *realm, struct dom_element *element, struct vm_string *name, struct vm_string *value, int important);
static int style_remove(struct vm_realm *realm, struct dom_element *element, struct vm_string *name, vm_value *old_value);
static int style_list_create(struct vm_realm *realm, struct style_list *list);
static void style_list_release(struct vm_realm *realm, struct style_list *list);
static int style_list_append(struct vm_realm *realm, struct style_list *list, struct vm_string *name, struct vm_string *value, int important);
static int style_list_remove_at(struct vm_realm *realm, struct style_list *list, uint32_t index);
static int style_list_collapse(struct vm_realm *realm, struct style_list *list);
static int style_valid(struct vm_realm *realm, const struct vm_string *name, const struct vm_string *value, int *valid);
static int style_canonical_decoration_line(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_filter(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_grid_empty_lines(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_grid_auto_flow(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_grid_placement(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_decoration_parts(const struct vm_string *value, struct wb_units parts[5]);
static int style_decoration_longhand(const struct vm_string *name);
static int style_grid_covers(const struct vm_string *shorthand, const struct vm_string *name);
static const char *const *style_shorthand_longhands(const struct vm_string *name);
static int style_flex_part(struct vm_realm *realm, const struct vm_string *shorthand, struct vm_string *value, const char *longhand, struct vm_string **part);
static int style_canonical_flex(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_wide_keyword(const struct vm_string *value);
static int style_canonical_overflow(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_comments(struct vm_realm *realm, struct vm_string *value, struct vm_string **out);
static int style_canonical_anchor(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_box_get(struct vm_realm *realm, const struct style_list *list, const struct vm_string *name, vm_value *result, int *present);
static int style_grid_get(struct vm_realm *realm, const struct style_list *list, const struct vm_string *name, vm_value *result, int *present);
static int style_grid_expand(struct vm_realm *realm, struct style_list *list, const struct vm_string *name, int *expanded);
static int style_grid_remove_covered(struct vm_realm *realm, struct style_list *list, const struct vm_string *name, int *removed);
static int style_decoration_get(struct vm_realm *realm, const struct style_list *list, const struct vm_string *name, vm_value *result, int *present);
static int style_decoration_expand(struct vm_realm *realm, struct style_list *list);
static int style_property_name(struct vm_realm *realm, vm_value value, struct vm_string **name);
static int style_standard_name(struct wb_units *name);
static int style_name_settable(const struct vm_string *name);
static int style_accessor(struct bind_window *window, const char *name, struct vm_string *property);
static int style_engine_knows(const char *name);
static int style_install_name(struct bind_window *window, const char *name);
static void style_camel_case(const char *name, int capital, char out[STYLE_NAME_MAX]);
static int style_is_space(uint16_t unit);
static int style_member_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_member_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_css_supports(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_factor_name(const struct vm_string *name);
static int style_name_starts(const struct vm_string *name, const char *prefix);
static int style_name_ends(const struct vm_string *name, const char *suffix);
static int style_canonical_factor(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_native_name(const struct vm_object *declaration, uint32_t index, vm_value *name, uint32_t *length);
static int style_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int style_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int style_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int style_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int style_prevent_extensions(struct vm_object *object, int *allowed);

/* The indexed properties of an element's declaration, which follow its style attribute. */
static const struct vm_native_operations style_native = {
	style_get_own,
	style_own_keys,
	style_define,
	style_delete,
	style_prevent_extensions
};

/* Reports whether the style engine reads a property of this CSS name. */
static int
style_engine_knows(
	const char *name)
{
	const char *known;
	size_t index;

	/* Each name the engine knows. */
	for (index = 0;; index++) {
		known = css_property_name(index);
		if (known == NULL)
			return 0;
		if (strcmp(known, name) == 0)
			return 1;
	}
}

/* Adds the accessors of one property: its CSS name, its camel-case name and, for -webkit-, its Webkit name. */
static int
style_install_name(
	struct bind_window *window,
	const char *name)
{
	struct vm_string *property;
	uint16_t units[STYLE_NAME_MAX];
	char camel[STYLE_NAME_MAX];
	const char *standard;
	size_t length;
	size_t index;
	int status;

	/* A name too long for the buffers is left out. */
	length = strlen(name);
	if (length + 1U > STYLE_NAME_MAX)
		return 0;

	/* The property's name, which the accessors keep: the standard one for an alias. */
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)name[index];
	standard = css_property_standard_name(units, length);
	if (standard == NULL)
		standard = name;
	property = vm_atom_from_ascii(window->realm->heap, standard);
	if (property == NULL)
		return ENOMEM;

	/* The CSS name, then the camel-case one. */
	status = style_accessor(window, name, property);
	if (status != 0)
		return status;
	style_camel_case(name, 0, camel);
	status = style_accessor(window, camel, property);
	if (status != 0)
		return status;

	/* A -webkit- name also has its "Webkit" form. */
	if (strncmp(name, "-webkit-", 8) != 0)
		return 0;
	style_camel_case(name, 1, camel);
	return style_accessor(window, camel, property);
}

/*
 * Adds an accessor to CSSStyleDeclaration's prototype for each property
 * the style engine knows, and for each one only the computed style lists:
 * by its CSS name, its camel-case name, and for a -webkit- name also the
 * camel-case name that starts with "Webkit".
 */
int
bind_style_install(
	struct bind_window *window)
{
	struct vm_object *css;
	struct vm_string *property;
	const char *name;
	size_t index;
	int status;

	/* Each name the engine knows. */
	for (index = 0;; index++) {
		name = css_property_name(index);
		if (name == NULL)
			break;
		status = style_install_name(window, name);
		if (status != 0)
			return status;
	}

	/* Each name only the computed style lists, unless the engine knows it too. */
	for (index = 0;; index++) {
		name = bind_computed_fallback_name(index);
		if (name == NULL)
			break;
		if (style_engine_knows(name))
			continue;
		status = style_install_name(window, name);
		if (status != 0)
			return status;
	}

	/* Exposes the CSSOM alias for the existing float property. */
	property = vm_atom_from_ascii(window->realm->heap, "float");
	if (property == NULL)
		return ENOMEM;

	/* Both inline and computed declarations use the ordinary float accessor. */
	status = style_accessor(window, "cssFloat", property);
	if (status != 0)
		return status;

	/* The CSS namespace consults the same declaration parser as inline style. */
	css = NULL;
	{
		/* The prelude may have made the namespace already (it adds methods written in the page's own language). */
		vm_value existing;
		vm_value key;

		key = vm_key_from_ascii(window->realm->heap, "CSS");
		if (key != VM_VALUE_EMPTY && vm_object_get(window->realm->global, key, &existing) == 0 && vm_value_is_object(existing))
			css = (struct vm_object *)vm_value_as_cell(existing);
	}
	if (css == NULL) {
		css = vm_object_create(window->realm->heap, window->realm->object_prototype);
		if (css == NULL)
			return ENOMEM;
		status = js_builtin_value(window->realm, window->realm->global, "CSS", vm_value_cell(css), JS_BUILTIN_METHOD);
		if (status != 0)
			return status;
	}
	status = bind_define_operation(window->realm, css, "supports", 2, style_css_supports);
	if (status != 0)
		return status;

	/* Succeeded: the prototype has the accessors. */
	return 0;
}

/*
 * Makes the CSSStyleDeclaration of an element's style attribute (style).
 */
int
bind_style(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *declaration;
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	window = bind_window_of(realm);
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The declaration, which keeps the element's object. */
	declaration = vm_object_create(realm->heap, window->prototypes[BIND_CSS_STYLE_DECLARATION]);
	if (declaration == NULL)
		return ENOMEM;
	declaration->kind = VM_KIND_PLATFORM;
	declaration->internal = this_value;
	declaration->native_operations = &style_native;

	/* Succeeded: the declaration. */
	*result = vm_value_cell(declaration);
	return 0;
}

/*
 * Sets an element's style from a text, as setting its cssText does
 * (element.style = "...").
 */
int
bind_style_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value declaration;
	int status;

	/* The element's declaration. */
	status = bind_style(realm, this_value, args, count, &declaration);
	if (status != 0)
		return status;

	/* Succeeded: its text is set. */
	status = style_css_text_set(realm, declaration, args, count, result);
	if (status != 0)
		return status;
	return 0;
}

/* Whether the text starts with "selector(" in any case. */
static int
style_has_selector_prefix(
	const uint16_t *units,
	size_t length)
{
	static const char prefix[] = "selector(";
	size_t index;
	uint16_t unit;

	if (length < sizeof(prefix) - 1U)
		return 0;
	for (index = 0; index < sizeof(prefix) - 1U; index++) {
		unit = units[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + ('a' - 'A'));
		if (unit != (uint16_t)prefix[index])
			return 0;
	}
	return 1;
}

/* Answers CSS.supports for a property/value or a simple parenthesized declaration. */
static int
style_css_supports(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *name;
	struct vm_string *value;
	struct vm_string *condition;
	struct vm_cell *name_root;
	struct wb_units units;
	struct css_query *query;
	size_t start;
	size_t end;
	int valid;
	int status;

	UNUSED_PARAMETER(this_value);
	valid = 0;
	if (count >= 2U) {
		/* The two-argument form uses the engine's actual declaration grammar. */
		status = style_property_name(realm, args[0], &name);
		if (status != 0)
			return status;
		name_root = &name->cell;
		status = vm_heap_add_root(realm->heap, &name_root);
		if (status != 0)
			return status;
		status = bind_to_string(realm, args[1], &value);
		if (status != 0) {
			vm_heap_remove_root(realm->heap, &name_root);
			return status;
		}
		status = style_valid(realm, name, value, &valid);
		vm_heap_remove_root(realm->heap, &name_root);
		if (status != 0)
			return status;
	} else {
		/* A basic condition is one declaration enclosed in parentheses. */
		status = bind_to_string(realm, count > 0U ? args[0] : VM_VALUE_UNDEFINED, &condition);
		if (status != 0)
			return status;
		wb_units_init(&units);
		status = vm_string_append_units(condition, &units);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
		start = 0;
		end = units.length;
		while (start < end && style_is_space(units.data[start]))
			start++;
		while (end > start && style_is_space(units.data[end - 1U]))
			end--;
		if (end > start + 2U && units.data[start] == '(' && units.data[end - 1U] == ')') {
			status = css_declaration_valid(realm->heap, units.data + start + 1U, end - start - 2U, &valid);
		} else if (end > start + 10U && units.data[end - 1U] == ')' && style_has_selector_prefix(units.data + start, end - start)) {
			/* selector(...) is true for a selector list the engine parses. */
			query = NULL;
			status = css_query_parse(realm->heap, units.data + start + 9U, end - start - 10U, &query);
			if (status == 0) {
				valid = 1;
				css_query_destroy(query);
			} else if (status == EINVAL) {
				status = 0;
			}
		}
		wb_units_release(&units);
		if (status != 0)
			return status;
	}

	/* Unsupported declarations and conditions are false. */
	*result = vm_value_boolean(valid);
	return 0;
}

/* Finds the element of the CSSStyleDeclaration a method's this value stands for. */
static int
style_element(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element)
{
	struct vm_object *object;
	struct dom_node *node;
	int is_object;
	int computed;
	int status;

	/* A computed declaration (ws074-p082) reaches here only to be changed, which it cannot be. */
	computed = bind_computed_element(this_value, element);
	if (computed) {
		status = bind_throw_dom(realm, "NoModificationAllowedError", "The computed style cannot be modified.");
		return status;
	}

	/* A platform object. */
	is_object = vm_value_is_object(this_value);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One the binding made. */
	object = (struct vm_object *)vm_value_as_cell(this_value);
	if (object->kind != VM_KIND_PLATFORM) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* That keeps an element's object. */
	node = bind_node_of(object->internal);
	if (node == NULL || node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the element. */
	*element = (struct dom_element *)node;
	return 0;
}

/*
 * Reads the declarations of an element's style attribute (none without the
 * attribute).  The element keeps the declarations a reader read from a
 * source, and later reads from the same source share them; a read that
 * means to change them (change) takes them over, so the element keeps
 * nothing until the change is written back.  exact (when given) tells
 * whether writing the declarations as text and reading it back gives the
 * same declarations, and key (when given) is the source they were read
 * from.
 */
static int
style_read(
	struct vm_realm *realm,
	struct dom_element *element,
	struct style_list *list,
	int change,
	int *exact,
	vm_value *key)
{
	struct dom_attribute *attribute;
	struct vm_string *style_atom;
	struct vm_string *source;
	struct vm_object *cache;
	struct wb_units units;
	vm_value from;
	unsigned index;
	int clean;
	int status;

	/* CSSOM's exact source is authoritative until an external attribute change reparses it. */
	source = element->inline_style_source;
	if (source == NULL) {
		style_atom = vm_atom_from_ascii(realm->heap, "style");
		if (style_atom == NULL)
			return ENOMEM;

		/* A declaration block without a current style attribute is empty. */
		attribute = dom_element_find_attribute(element, DOM_NS_NONE, style_atom);
		if (attribute != NULL)
			source = attribute->value;
	}
	from = VM_VALUE_NULL;
	if (source != NULL)
		from = vm_value_cell(source);
	if (key != NULL)
		*key = from;

	/* The declarations read before from the same source. */
	cache = element->inline_style_cache;
	if (cache != NULL && cache->elements[0] == from) {
		list->rooted = 0;
		for (index = 0; index < 3U; index++) {
			list->roots[index] = vm_value_as_cell(cache->elements[index + 1U]);
			status = vm_heap_add_root(realm->heap, &list->roots[index]);
			if (status != 0) {
				style_list_release(realm, list);
				return status;
			}
			list->rooted++;
		}
		list->names = (struct vm_object *)list->roots[0];
		list->values = (struct vm_object *)list->roots[1];
		list->priorities = (struct vm_object *)list->roots[2];
		if (exact != NULL)
			*exact = vm_to_boolean(cache->elements[4]);

		/* The one who changes them writes them back (or leaves the element with nothing kept). */
		if (change)
			cache->elements[0] = VM_VALUE_UNDEFINED;
		return 0;
	}

	/* Empty lists. */
	status = style_list_create(realm, list);
	if (status != 0)
		return status;

	/* Its characters, cut into declarations. */
	clean = 1;
	if (source != NULL) {
		wb_units_init(&units);
		status = vm_string_append_units(source, &units);
		if (status == 0)
			status = style_parse(realm, units.data, units.length, list, &clean);
		wb_units_release(&units);
		if (status != 0) {
			style_list_release(realm, list);
			return status;
		}
	}
	if (exact != NULL)
		*exact = clean;

	/* A reader shares them with the later readers (an element with no source has nothing worth keeping). */
	if (!change && source != NULL) {
		status = style_cache_store(realm, element, list, from, clean);
		if (status != 0) {
			style_list_release(realm, list);
			return status;
		}
	}

	/* Succeeded: the declarations. */
	return 0;
}

/*
 * Keeps declarations as the ones an element's style reads from a source.
 * The slots of the element's array are the source, the three arrays and
 * whether the declarations are exact; the source is kept as a cell, so it
 * cannot be taken for another string of the same address.
 */
static int
style_cache_store(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct style_list *list,
	vm_value key,
	int exact)
{
	struct vm_object *cache;
	struct vm_cell *root;
	int32_t index;
	int status;

	/* The element's array, made the first time. */
	cache = element->inline_style_cache;
	if (cache == NULL) {
		status = bind_array_create(realm, &cache);
		if (status != 0)
			return status;
		root = &cache->cell;
		status = vm_heap_add_root(realm->heap, &root);
		if (status != 0)
			return status;
		for (index = 0; index < 5 && status == 0; index++)
			status = vm_object_define(realm->heap, cache, vm_value_int32(index), VM_VALUE_UNDEFINED, VM_PROPERTY_DEFAULT);
		vm_heap_remove_root(realm->heap, &root);
		if (status != 0)
			return status;
		element->inline_style_cache = cache;
		dom_node_barrier(&element->node, cache);
	}

	/* Succeeded: the declarations and the source they stand for (stored with no allocation before the barrier). */
	cache->elements[1] = vm_value_cell(list->names);
	cache->elements[2] = vm_value_cell(list->values);
	cache->elements[3] = vm_value_cell(list->priorities);
	cache->elements[4] = vm_value_boolean(exact);
	cache->elements[0] = key;
	vm_heap_barrier_owner(realm->heap, &cache->cell);
	return 0;
}

/* Tells whether a character is a hexadecimal digit. */
static inline int
style_scan_is_hex(int32_t unit)
{
	return (unit >= '0' && unit <= '9') || (unit >= 'a' && unit <= 'f') || (unit >= 'A' && unit <= 'F');
}

/*
 * Reads one character of a declaration block as the style sheet tokenizer
 * reads it (next is the character after it, or -1 at the end) and tells
 * how many characters it takes: two for an escape and for the two that
 * open or close a comment.  *plain is 1 for a character outside strings,
 * comments and escapes, whose meaning (a semicolon, a colon) is the
 * caller's.
 */
static inline size_t
style_scan_step(
	struct style_scan *scan,
	int32_t unit,
	int32_t next,
	int *plain)
{
	/* The line feed of a carriage return and line feed an escape took is the same line break. */
	*plain = 0;
	if (scan->line) {
		scan->line = 0;
		if (unit == 0x0a)
			return 1;
	}

	/* An unquoted URL (or a bad one) runs to its parenthesis; whitespace after "url(" waits for what comes next. */
	if (scan->url == 1 && (unit == ' ' || unit == '\t' || unit == 0x0a || unit == 0x0c || unit == 0x0d))
		return 1;
	if (scan->url == 1)
		scan->url = unit == '"' || unit == '\'' ? 0 : 2;
	if (scan->url == 2) {
		if (unit == '\\' && next != -1 && next != 0x0a && next != 0x0c && next != 0x0d)
			return 2;
		if (unit == ')') {
			scan->url = 0;
			if (scan->depth > 0)
				scan->depth--;
			*plain = 1;
		}
		return 1;
	}

	/* A comment ends at its star and slash. */
	if (scan->comment) {
		if (unit == '*' && next == '/') {
			scan->comment = 0;
			return 2;
		}
		return 1;
	}

	/* A string ends at its quote or (a bad string) at a line break; an escape takes the next character. */
	if (scan->quote != 0) {
		/* A hexadecimal escape takes up to six digits and one whitespace character after them. */
		if (scan->hex != 0) {
			if (scan->hex > 1 && style_scan_is_hex(unit)) {
				scan->hex--;
				return 1;
			}
			scan->hex = 0;
			if (unit == ' ' || unit == '\t' || unit == 0x0a || unit == 0x0c || unit == 0x0d) {
				if (unit == 0x0d && next == 0x0a)
					scan->line = 1;
				return 1;
			}
		}
		if (unit == '\\' && next != -1) {
			if (next == 0x0d)
				scan->line = 1;
			else if (style_scan_is_hex(next))
				scan->hex = 6;
			return 2;
		}
		if (unit == scan->quote || unit == 0x0a || unit == 0x0c || unit == 0x0d)
			scan->quote = 0;
		return 1;
	}

	/* Outside strings a backslash escapes the next character unless a line break or the end follows it. */
	if (unit == '\\' && next != -1 && next != 0x0a && next != 0x0c && next != 0x0d) {
		scan->ident = 4;
		return 2;
	}
	if (unit == '/' && next == '*') {
		scan->ident = 0;
		scan->comment = 1;
		return 2;
	}

	/* The name "url" right before a parenthesis starts a URL. */
	*plain = 1;
	if ((unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z') || (unit >= '0' && unit <= '9') || unit == '-' || unit == '_' || unit >= 0x80) {
		if (scan->ident == 0 && (unit | 0x20) == 'u')
			scan->ident = 1;
		else if (scan->ident == 1 && (unit | 0x20) == 'r')
			scan->ident = 2;
		else if (scan->ident == 2 && (unit | 0x20) == 'l')
			scan->ident = 3;
		else
			scan->ident = 4;
		return 1;
	}
	if (unit == '(' && scan->ident == 3)
		scan->url = 1;

	/* A name after a number sign or an at sign is a hash or an at-keyword, not "url". */
	scan->ident = unit == '#' || unit == '@' ? 4 : 0;

	/* Anything else: a quote, the blocks (a closing character of another kind is one of the block's), and the caller's characters. */
	if (unit == '"' || unit == '\'') {
		scan->quote = (uint16_t)unit;
	} else if (unit == '(' || unit == '[' || unit == '{') {
		if (scan->depth < STYLE_SCAN_NEST)
			scan->closers[scan->depth] = unit == '(' ? ')' : (unit == '[' ? ']' : '}');
		scan->depth++;
	} else if ((unit == ')' || unit == ']' || unit == '}') && scan->depth > 0 &&
	    (scan->depth > STYLE_SCAN_NEST || scan->closers[scan->depth - 1U] == unit)) {
		scan->depth--;
	}
	return 1;
}

/*
 * Follows one character of a value (at, read by style_scan_step with
 * plain; skip for whitespace and a comment's characters) toward the
 * "!important" at its end.
 */
static inline void
style_priority_step(
	struct style_priority *priority,
	uint16_t unit,
	size_t at,
	int plain,
	int skip)
{
	static const char word[] = "important";

	/* Whitespace and comments go between the parts, and end the word. */
	if (skip) {
		if (priority->state == 2)
			priority->state = 3;
		return;
	}

	/* A "!" starts it again; the word follows it in any case. */
	if (plain && unit == '!') {
		priority->state = 1;
		priority->bang = at;
		priority->matched = 0;
		return;
	}
	if (plain && (priority->state == 1 || priority->state == 2) && priority->matched < sizeof(word) - 1U &&
	    (unit | 0x20U) == (uint16_t)word[priority->matched]) {
		priority->state = 2;
		priority->matched++;
		return;
	}

	/* Anything else is no priority's. */
	priority->state = 0;
}

/* Tells whether a value followed to its end ends in "!important". */
static inline int
style_priority_found(
	const struct style_priority *priority)
{
	return (priority->state == 2 || priority->state == 3) && priority->matched == 9U;
}

/* The characters that mean something to the cutting of a declaration block. */
static const unsigned char style_scan_special[0x80] = {
	['"'] = 1, ['\''] = 1, ['('] = 1, [')'] = 1, ['['] = 1, [']'] = 1, ['{'] = 1, ['}'] = 1,
	[';'] = 1, [':'] = 1, ['/'] = 1, ['\\'] = 1,
};

/*
 * Tells whether a property name or a value is written and read back as the
 * declaration it is: it is not empty, has no whitespace at either end, has
 * no semicolon outside parentheses and quotes (and no colon in a name),
 * leaves no parenthesis or quote open, and (a value) does not end in
 * "!important".
 */
static int
style_round_trips(
	const struct vm_string *text,
	int name)
{
	const unsigned char *narrow;
	const uint16_t *wide;
	struct style_priority priority;
	struct style_scan scan;
	uint16_t unit;
	int32_t next;
	size_t length;
	size_t at;
	size_t step;
	size_t back;
	int comment;
	int plain;

	/* Whitespace at an end. */
	length = text->length;
	if (length == 0)
		return 0;
	narrow = NULL;
	wide = NULL;
	if ((text->flags & VM_STRING_WIDE) != 0)
		wide = vm_string_units(text);
	else
		narrow = vm_string_latin1(text);
	if (style_is_space(wide != NULL ? wide[0] : narrow[0]) || style_is_space(wide != NULL ? wide[length - 1U] : narrow[length - 1U]))
		return 0;

	/* Characters with no meaning to the cutting read back as they are; others are read as the cutting reads them. */
	for (at = 0; at < length; at++) {
		unit = wide != NULL ? wide[at] : narrow[at];
		if (unit < 0x80U && style_scan_special[unit])
			break;
	}
	memset(&scan, 0, sizeof(scan));
	memset(&priority, 0, sizeof(priority));
	if (at < length)
		at = 0;
	for (; at < length; at += step) {
		unit = wide != NULL ? wide[at] : narrow[at];
		next = -1;
		if (at + 1U < length)
			next = wide != NULL ? wide[at + 1U] : narrow[at + 1U];
		comment = scan.comment;
		step = style_scan_step(&scan, unit, next, &plain);
		style_priority_step(&priority, unit, at, plain, comment || scan.comment || (plain && style_is_space(unit)));

		/* A name is cut at its first colon; a value at a semicolon outside blocks. */
		if (plain && unit == ':' && name)
			return 0;
		if (plain && unit == ';' && scan.depth == 0)
			return 0;

		/* A backslash at the end would escape the semicolon written after it. */
		if (plain && unit == '\\')
			return 0;
	}
	if (scan.quote != 0 || scan.comment || scan.depth != 0)
		return 0;
	if (name)
		return 1;

	/* A value that ends in "!important" (comments after it too) is read as the priority. */
	if (style_priority_found(&priority))
		return 0;
	if (length >= 10U) {
		static const char word[] = "important";
		size_t index;

		for (index = 0; index < 9U; index++) {
			unit = wide != NULL ? wide[length - 9U + index] : narrow[length - 9U + index];
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit + 0x20U);
			if (unit != (uint16_t)word[index])
				break;
		}
		if (index == 9U) {
			back = length - 9U;
			while (back > 0 && style_is_space(wide != NULL ? wide[back - 1U] : narrow[back - 1U]))
				back--;
			if (back > 0 && (wide != NULL ? wide[back - 1U] : narrow[back - 1U]) == '!')
				return 0;
		}
	}

	/* Succeeded: the text reads back as itself. */
	return 1;
}

/*
 * Makes a value as a declaration keeps it: trimmed, with a string,
 * comment or block left open closed as the end of a style sheet closes
 * it.  *out is NULL for a value that cannot be one declaration's
 * (nothing, a semicolon, a priority, a backslash at the end outside
 * strings).
 */
static int
style_value_close(
	struct vm_realm *realm,
	struct vm_string *value,
	struct vm_string **out)
{
	static const uint16_t comment_end[2] = { '*', '/' };
	struct style_scan scan;
	struct wb_units units;
	uint16_t unit;
	int32_t next;
	size_t start;
	size_t end;
	size_t at;
	size_t step;
	int plain;
	int stray;
	int status;

	/* A value that reads back as itself is kept as it is. */
	*out = value;
	if (style_round_trips(value, 0))
		return 0;

	/* The trimmed characters, and what is left open at their end. */
	*out = NULL;
	wb_units_init(&units);
	status = vm_string_append_units(value, &units);
	start = 0;
	end = units.length;
	style_trim(units.data, &start, &end);
	memset(&scan, 0, sizeof(scan));
	stray = 0;
	for (at = start; status == 0 && at < end; at += step) {
		unit = units.data[at];
		next = at + 1U < end ? (int32_t)units.data[at + 1U] : -1;

		/* A backslash that ends a string escapes nothing, and goes. */
		if (scan.quote != 0 && unit == '\\' && next == -1) {
			end--;
			break;
		}
		step = style_scan_step(&scan, unit, next, &plain);
		stray = plain && unit == '\\';
	}

	/* The closing characters after them, the latest block's first (blocks too deep to tell apart are no value's). */
	units.length = end;
	if (status == 0 && scan.quote != 0)
		status = wb_units_append(&units, &scan.quote, 1);
	if (status == 0 && scan.comment)
		status = wb_units_append(&units, comment_end, 2);
	if (scan.depth > STYLE_SCAN_NEST)
		stray = 1;
	while (status == 0 && !stray && scan.depth > 0) {
		scan.depth--;
		status = wb_units_append(&units, scan.closers + scan.depth, 1);
	}
	if (status == 0 && !stray) {
		*out = vm_string_from_units(realm->heap, units.data + start, units.length - start);
		if (*out == NULL)
			status = ENOMEM;
		else if ((*out)->length != 0U && !style_round_trips(*out, 0))
			*out = NULL;
	}
	wb_units_release(&units);
	return status;
}

/*
 * Cuts a declaration block's text into declarations at the semicolons
 * outside blocks, strings and comments, as the style sheet parser cuts it.
 */
static int
style_parse(
	struct vm_realm *realm,
	const uint16_t *units,
	size_t length,
	struct style_list *list,
	int *clean)
{
	struct style_scan scan;
	size_t start;
	size_t at;
	size_t step;
	int32_t next;
	int plain;
	int stray;
	int status;

	/* Each declaration up to its semicolon. */
	memset(&scan, 0, sizeof(scan));
	start = 0;
	stray = 0;
	for (at = 0; at < length; at += step) {
		next = at + 1U < length ? (int32_t)units[at + 1U] : -1;
		step = style_scan_step(&scan, units[at], next, &plain);
		stray = plain && units[at] == '\\';
		if (plain && units[at] == ';' && scan.depth == 0) {
			status = style_parse_one(realm, units, start, at, 0, list);
			if (status != 0)
				return status;
			start = at + 1U;
		}
	}

	/* The last one up to the end, maybe cut in the open (a backslash at the end would escape what is written after it). */
	*clean = scan.quote == 0 && !scan.comment && scan.depth == 0 && !stray;
	status = style_parse_one(realm, units, start, length, !*clean, list);
	if (status != 0)
		return status;

	/* Each property once, as the style sheet parser keeps it. */
	status = style_list_collapse(realm, list);
	if (status != 0)
		return status;

	/* Succeeded: every declaration is read. */
	return 0;
}

/*
 * Reads one declaration ("name: value" with an optional !important) and
 * appends it; one without a name, or without a value when it is not a
 * custom property's, is dropped.  The value of one left open at the end
 * of the text has its quote and parentheses closed.
 */
static int
style_parse_one(
	struct vm_realm *realm,
	const uint16_t *units,
	size_t start,
	size_t end,
	int open,
	struct style_list *list)
{
	struct vm_string *name;
	struct vm_string *value;
	struct vm_cell *name_root;
	struct vm_cell *value_root;
	int valid;
	int plain;
	struct style_scan scan;
	struct wb_units lower;
	size_t step;
	size_t raw_end;
	size_t stripped;
	size_t colon;
	size_t name_start;
	size_t name_end;
	size_t value_start;
	size_t index;
	int important;
	int custom;
	int status;

	/* The colon between the name and the value (not one in a string, a comment or an escape). */
	memset(&scan, 0, sizeof(scan));
	for (colon = start; colon < end; colon += step) {
		step = style_scan_step(&scan, units[colon], colon + 1U < end ? (int32_t)units[colon + 1U] : -1, &plain);
		if (plain && units[colon] == ':')
			break;
	}
	if (colon >= end)
		return 0;

	/* The name and the value, whitespace trimmed, the value without its !important (one in a string or a block the end left open holds it). */
	name_start = start;
	name_end = colon;
	style_trim(units, &name_start, &name_end);
	value_start = colon + 1U;
	raw_end = end;
	style_trim(units, &value_start, &end);
	important = style_strip_important(units, value_start, &end);

	/* Nothing before the colon is no declaration, nor is a value with a second priority (an empty value is a custom property's alone). */
	if (name_end == name_start)
		return 0;
	stripped = end;
	if (important && style_strip_important(units, value_start, &stripped))
		return 0;

	/* The name's characters, as an identifier reads them (a plain one as it is). */
	wb_units_init(&lower);
	for (index = name_start; index < name_end && units[index] != '\\' && units[index] != '/' && !style_is_space(units[index]); index++)
		continue;
	valid = 1;
	if (index == name_end)
		status = wb_units_append(&lower, units + name_start, name_end - name_start);
	else
		status = style_name_decode(units, name_start, name_end, &lower, &valid);
	if (status != 0 || !valid) {
		wb_units_release(&lower);
		return status;
	}

	/* In lower case, but a custom property's as it is. */
	custom = 0;
	if (lower.length >= 2U &&
	    lower.data[0] == '-' &&
	    lower.data[1] == '-')
		custom = 1;
	if (end == value_start && !custom) {
		wb_units_release(&lower);
		return 0;
	}
	for (index = 0; !custom && index < lower.length; index++) {
		if (lower.data[index] >= 'A' &&
		    lower.data[index] <= 'Z')
			lower.data[index] = (uint16_t)(lower.data[index] + 0x20U);
	}
	status = 0;
	if (!custom)
		status = style_standard_name(&lower);
	if (status != 0) {
		wb_units_release(&lower);
		return status;
	}

	/* The name's atom. */
	name = vm_atom_from_units(realm->heap, lower.data, lower.length);
	wb_units_release(&lower);
	if (name == NULL)
		return ENOMEM;
	name_root = &name->cell;
	status = vm_heap_add_root(realm->heap, &name_root);
	if (status != 0)
		return status;

	/* The value as it is written. */
	value = vm_string_from_units(realm->heap, units + value_start, end - value_start);
	if (value == NULL) {
		vm_heap_remove_root(realm->heap, &name_root);
		return ENOMEM;
	}

	/* Validation may allocate, so a fresh value has its own placeholder before native parsing. */
	value_root = &value->cell;
	status = vm_heap_add_root(realm->heap, &value_root);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &name_root);
		return status;
	}

	/* One that a line break cut in a string does not read back once written, and goes. */
	if (!open && end != value_start && raw_end != end && (units[end - 1U] == '\\' || style_line_break(units, end, raw_end)) && !style_round_trips(value, 0)) {
		vm_heap_remove_root(realm->heap, &value_root);
		vm_heap_remove_root(realm->heap, &name_root);
		return 0;
	}

	/* Closed, as later text cannot go into it. */
	if (open) {
		status = style_value_close(realm, value, &value);
		if (status == 0 && value == NULL) {
			vm_heap_remove_root(realm->heap, &value_root);
			vm_heap_remove_root(realm->heap, &name_root);
			return 0;
		}
		if (value != NULL)
			value_root = &value->cell;
	}

	/*
	 * A declaration is kept when its name reads back as itself and the
	 * engine reads it (a custom property's value only when the end
	 * closed it or it has a character that can make it one the syntax
	 * does not allow).
	 */
	valid = style_name_settable(name);
	if (status == 0 && valid && (!custom || open || style_value_suspect(units, value_start, end)))
		status = style_valid(realm, name, value, &valid);
	if (status == 0 &&
	    valid)
		status = style_list_append(realm, list, name, value, important);
	vm_heap_remove_root(realm->heap, &value_root);
	vm_heap_remove_root(realm->heap, &name_root);
	if (status != 0)
		return status;

	/* Succeeded: the valid declaration was kept, or the invalid selected factor was ignored. */
	return 0;
}

/* Tells whether a run of characters holds a line break. */
static int
style_line_break(
	const uint16_t *units,
	size_t start,
	size_t end)
{
	for (; start < end; start++) {
		if (units[start] == 0x0a || units[start] == 0x0c || units[start] == 0x0d)
			return 1;
	}
	return 0;
}

/*
 * Tells whether a custom property's value has a character that can make
 * it one the syntax does not allow: a quote (a bad string), a closing
 * parenthesis (a bad URL, or one that closes no block), bracket or brace,
 * or a "!".
 */
static int
style_value_suspect(
	const uint16_t *units,
	size_t start,
	size_t end)
{
	for (; start < end; start++) {
		switch (units[start]) {
		case '"':
		case '\'':
		case ')':
		case ']':
		case '}':
		case '!':
			return 1;
		default:
			break;
		}
	}
	return 0;
}

/*
 * Reads a declaration's name as the tokenizer reads an identifier: the
 * comments and whitespace around it go and an escape stands for its
 * character.  *ok is 0 for a name that is not one identifier's text.
 */
static int
style_name_decode(
	const uint16_t *units,
	size_t start,
	size_t end,
	struct wb_units *out,
	int *ok)
{
	uint16_t pair[2];
	uint32_t value;
	size_t digits;
	size_t at;
	int status;

	/* The comments and whitespace before it. */
	*ok = 0;
	at = start;
	while (at < end) {
		if (style_is_space(units[at])) {
			at++;
		} else if (at + 1U < end && units[at] == '/' && units[at + 1U] == '*') {
			for (at += 2U; at + 1U < end && (units[at] != '*' || units[at + 1U] != '/'); at++)
				continue;
			at = at + 1U < end ? at + 2U : end;
		} else {
			break;
		}
	}

	/* Its characters up to a comment or whitespace. */
	status = 0;
	while (status == 0 && at < end && !style_is_space(units[at]) &&
	       !(at + 1U < end && units[at] == '/' && units[at + 1U] == '*')) {
		if (units[at] != '\\') {
			status = wb_units_append(out, units + at, 1);
			at++;
			continue;
		}

		/* A backslash before a line break or the end is no escape, so no identifier's. */
		at++;
		if (at == end || units[at] == 0x0a || units[at] == 0x0c || units[at] == 0x0d)
			return 0;

		/* Up to six hex digits and one whitespace after them, or the character itself. */
		value = 0;
		for (digits = 0; digits < 6U && at < end; digits++, at++) {
			if (units[at] >= '0' && units[at] <= '9')
				value = value * 16U + (uint32_t)(units[at] - '0');
			else if ((units[at] | 0x20U) >= 'a' && (units[at] | 0x20U) <= 'f')
				value = value * 16U + (uint32_t)((units[at] | 0x20U) - 'a' + 10U);
			else
				break;
		}
		if (digits == 0) {
			status = wb_units_append(out, units + at, 1);
			at++;
			continue;
		}
		if (at < end && units[at] == 0x0d && at + 1U < end && units[at + 1U] == 0x0a)
			at += 2U;
		else if (at < end && style_is_space(units[at]))
			at++;
		if (value == 0 || value > 0x10ffffU || (value >= 0xd800U && value <= 0xdfffU))
			value = 0xfffdU;
		if (value < 0x10000U) {
			pair[0] = (uint16_t)value;
			status = wb_units_append(out, pair, 1);
		} else {
			pair[0] = (uint16_t)(0xd800U + ((value - 0x10000U) >> 10));
			pair[1] = (uint16_t)(0xdc00U + ((value - 0x10000U) & 0x3ffU));
			status = wb_units_append(out, pair, 2);
		}
	}
	if (status != 0)
		return status;

	/* Only comments and whitespace after it. */
	while (at < end) {
		if (style_is_space(units[at])) {
			at++;
		} else if (at + 1U < end && units[at] == '/' && units[at + 1U] == '*') {
			for (at += 2U; at + 1U < end && (units[at] != '*' || units[at + 1U] != '/'); at++)
				continue;
			at = at + 1U < end ? at + 2U : end;
		} else {
			return 0;
		}
	}

	/* Succeeded: the name is in out, unless it was nothing. */
	*ok = out->length != 0;
	return 0;
}

/* Moves the start of a run of characters past its leading whitespace and its end before its trailing whitespace. */
static void
style_trim(
	const uint16_t *units,
	size_t *start,
	size_t *end)
{
	int space;

	/* The leading whitespace. */
	while (*start < *end) {
		space = style_is_space(units[*start]);
		if (!space)
			break;
		(*start)++;
	}

	/* The trailing whitespace. */
	while (*end > *start) {
		space = style_is_space(units[*end - 1U]);
		if (!space)
			break;
		(*end)--;
	}
}

/*
 * Tells whether a trimmed value ends in "!important" as the style sheet
 * parser reads it (the word in any case, whitespace and comments allowed
 * around the "!" and after the word; not in a string or a block the end
 * leaves open, but after a comment it does), and if it does moves its
 * end before the "!" and the whitespace before it.
 */
static int
style_strip_important(
	const uint16_t *units,
	size_t start,
	size_t *end)
{
	struct style_priority priority;
	struct style_scan scan;
	size_t at;
	size_t step;
	int comment;
	int plain;

	/* A value without a "!" has none (most do not). */
	for (at = start; at < *end && units[at] != '!'; at++)
		continue;
	if (at == *end)
		return 0;

	/* The value as the tokenizer reads it, up to its end. */
	memset(&scan, 0, sizeof(scan));
	memset(&priority, 0, sizeof(priority));
	for (at = start; at < *end; at += step) {
		comment = scan.comment;
		step = style_scan_step(&scan, units[at], at + 1U < *end ? (int32_t)units[at + 1U] : -1, &plain);
		style_priority_step(&priority, units[at], at, plain, comment || scan.comment || (plain && style_is_space(units[at])));
	}
	if (!style_priority_found(&priority) || scan.quote != 0 || scan.depth != 0)
		return 0;

	/* Succeeded: the value ends before the "!" and the whitespace before it. */
	*end = priority.bang;
	style_trim(units, &start, end);
	return 1;
}

/* Writes declarations to an element's style attribute as other browsers serialize them. */
static int
style_write(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct style_list *list,
	struct vm_string **written)
{
	struct vm_string *source;
	struct vm_string *text;
	struct vm_cell *roots[2];
	struct wb_units raw;
	struct wb_units visible;
	unsigned index;
	unsigned registered;
	int factors;
	int status;

	/* Separate exact declaration source from its public canonical string before touching the DOM. */
	wb_units_init(&raw);
	wb_units_init(&visible);
	roots[0] = NULL;
	roots[1] = NULL;
	registered = 0;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup owns only successfully acquired string placeholders. */
		registered++;
	}

	/* Raw list values retain precision, while public number components use the canonical display representation. */
	status = style_serialize(realm, list, 0, &raw);
	if (status != 0)
		goto cleanup;
	factors = 0;
	for (index = 0; index < list->names->length; index++)
		factors |= style_factor_name((const struct vm_string *)vm_value_as_cell(list->names->elements[index]));
	if (factors) {
		status = style_serialize(realm, list, 1, &visible);
		if (status != 0)
			goto cleanup;
	}
	source = vm_string_from_units(realm->heap, raw.data, raw.length);
	if (source == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The exact source survives the following serialized-string allocation. */
	roots[0] = &source->cell;
	text = source;
	if (factors)
		text = vm_string_from_units(realm->heap, visible.data, visible.length);
	if (text == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The DOM owns updating-flag, commit-versus-notification and reentrant restoration semantics. */
	roots[1] = &text->cell;
	status = dom_element_set_style_attribute(element, source, text);
	*written = source;

cleanup:
	/* Native buffers and acquired roots never outlive this synchronous publication frame. */
	wb_units_release(&visible);
	wb_units_release(&raw);
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Preserve conversion, allocation and committed notification errors. */
	if (status != 0)
		return status;

	/* Succeeded: exact specified declarations and public attribute serialization are synchronized. */
	return 0;
}

/* Writes declarations as "name: value;" (with " !important" when they are), separated by spaces. */
static int
style_serialize(
	struct vm_realm *realm,
	const struct style_list *list,
	int canonical,
	struct wb_units *units)
{
	static const uint16_t colon[] = {':', ' '};
	static const uint16_t important[] = {' ', '!', 'i', 'm', 'p', 'o', 'r', 't', 'a', 'n', 't'};
	static const uint16_t semicolon = ';';
	static const uint16_t space = ' ';
	const struct vm_string *name;
	struct vm_string *value;
	uint32_t index;
	int priority;
	int status;

	/* Each declaration. */
	status = 0;
	for (index = 0; index < list->names->length && status == 0; index++) {
		name = (const struct vm_string *)vm_value_as_cell(list->names->elements[index]);
		value = (struct vm_string *)vm_value_as_cell(list->values->elements[index]);
		priority = vm_to_boolean(list->priorities->elements[index]);

		/* A public view canonicalizes a component without rewriting the underlying declaration value. */
		if (canonical) {
			status = style_canonical_factor(realm, name, value, &value);
			if (status != 0)
				break;
		}

		/* A space before every declaration but the first. */
		if (index > 0)
			status = wb_units_append(units, &space, 1);

		/* The name, the colon, the value, the priority and the semicolon. */
		if (status == 0)
			status = vm_string_append_units(name, units);
		if (status == 0)
			status = wb_units_append(units, colon, 2);
		if (status == 0)
			status = vm_string_append_units(value, units);
		if (status == 0 &&
		    priority)
			status = wb_units_append(units, important, sizeof(important) / sizeof(important[0]));
		if (status == 0)
			status = wb_units_append(units, &semicolon, 1);
	}

	/* A failure to grow the text. */
	if (status != 0)
		return status;

	/* Succeeded: the text. */
	return 0;
}

/* Tells whether declarations have a property, and where the first one is. */
static int
style_find(
	const struct style_list *list,
	const struct vm_string *name,
	uint32_t *index)
{
	const struct vm_string *other;
	uint32_t at;
	int same;

	/* Compares each name. */
	for (at = 0; at < list->names->length; at++) {
		other = (const struct vm_string *)vm_value_as_cell(list->names->elements[at]);
		same = vm_string_equal(other, name);
		if (same) {
			*index = at;
			return 1;
		}
	}

	/* The property is not there. */
	return 0;
}

/*
 * Sets a property of an element's style to a value (the value is kept
 * only when the style engine reads it): the first declaration of it takes
 * the value and the others go, or a new one is appended.
 */
static int
style_set(
	struct vm_realm *realm,
	struct dom_element *element,
	struct vm_string *name,
	struct vm_string *value,
	int important)
{
	struct style_list list;
	struct vm_string *written;
	struct vm_cell *roots[2];
	uint32_t index;
	uint32_t later;
	uint32_t length;
	unsigned registered;
	vm_value key;
	int expanded;
	int present;
	int read_exact;
	int exact;
	int valid;
	int status;

	/* Caller strings survive validation, list creation and attribute publication. */
	roots[0] = &name->cell;
	roots[1] = &value->cell;
	registered = 0;
	while (registered < 2U) {
		status = vm_heap_add_root(realm->heap, &roots[registered]);
		if (status != 0)
			goto roots_cleanup;
		registered++;
	}

	/* A value that is not one declaration's, or that the engine does not read, changes nothing. */
	status = style_value_close(realm, value, &value);
	if (status != 0 || value == NULL)
		goto roots_cleanup;
	roots[1] = &value->cell;
	status = style_valid(realm, name, value, &valid);
	if (status != 0)
		goto roots_cleanup;
	if (!valid)
		goto roots_cleanup;
	status = style_canonical_comments(realm, value, &value);
	if (status != 0)
		goto roots_cleanup;
	roots[1] = &value->cell;

	/* A value of whitespace or comments alone is empty, which only a custom property's can be. */
	if (value->length == 0U && !style_name_starts(name, "--"))
		goto roots_cleanup;
	status = style_canonical_overflow(realm, name, value, &value);
	if (status != 0)
		goto roots_cleanup;
	roots[1] = &value->cell;
	status = style_canonical_decoration_line(realm, name, value, &value);
	if (status != 0)
		goto roots_cleanup;
	roots[1] = &value->cell;
	status = style_canonical_grid_empty_lines(realm, name, value, &value);
	if (status != 0)
		goto roots_cleanup;
	roots[1] = &value->cell;
	status = style_canonical_grid_auto_flow(realm, name, value, &value);
	if (status != 0)
		goto roots_cleanup;
	roots[1] = &value->cell;
	status = style_canonical_grid_placement(realm, name, value, &value);
	if (status != 0)
		goto roots_cleanup;
	roots[1] = &value->cell;
	status = style_canonical_flex(realm, name, value, &value);
	if (status != 0)
		goto roots_cleanup;
	roots[1] = &value->cell;
	status = style_canonical_anchor(realm, name, value, &value);
	if (status != 0)
		goto roots_cleanup;
	roots[1] = &value->cell;
	status = style_canonical_filter(realm, name, value, &value);
	if (status != 0)
		goto roots_cleanup;
	roots[1] = &value->cell;

	/* The declarations as they are, and whether they read back as they are written (the name and the value do). */
	status = style_read(realm, element, &list, 1, &read_exact, &key);
	if (status != 0)
		goto roots_cleanup;
	length = list.names->length;
	exact = read_exact;
	if (vm_string_equal_ascii(name, "text-decoration")) {
		/* A later shorthand replaces all four earlier longhand values. */
		index = 0U;
		while (index < list.names->length) {
			struct vm_string *earlier;

			earlier = (struct vm_string *)vm_value_as_cell(list.names->elements[index]);
			if (!style_decoration_longhand(earlier)) {
				index++;
				continue;
			}
			status = style_list_remove_at(realm, &list, index);
			if (status != 0)
				goto cleanup;
		}
	}
	if (style_decoration_longhand(name)) {
		exact = 0;
		status = style_decoration_expand(realm, &list);
		if (status != 0)
			goto cleanup;
	}

	/* A grid shorthand replaces its earlier longhands; a longhand splits a grid shorthand that sets it. */
	expanded = 0;
	present = 0;
	status = style_grid_remove_covered(realm, &list, name, &present);
	if (status == 0)
		status = style_grid_expand(realm, &list, name, &expanded);
	if (status != 0)
		goto cleanup;
	if (expanded)
		exact = 0;
	if (expanded || present)
		length = UINT32_MAX;

	/* The only declaration of it with the same value and priority changes nothing (the element keeps it as read). */
	present = style_find(&list, name, &index);
	if (present && list.names->length == length &&
	    (vm_to_boolean(list.priorities->elements[index]) != 0) == (important != 0) &&
	    vm_string_equal((const struct vm_string *)vm_value_as_cell(list.values->elements[index]), value)) {
		for (later = index + 1U; later < length; later++) {
			if (vm_string_equal((const struct vm_string *)vm_value_as_cell(list.names->elements[later]), name))
				break;
		}
		if (later == length) {
			if (key != VM_VALUE_NULL)
				(void)style_cache_store(realm, element, &list, key, read_exact);
			goto cleanup;
		}
	}

	/* A property not there is appended. */
	if (!present) {
		status = style_list_append(realm, &list, name, value, important);
		if (status != 0)
			goto cleanup;
	} else {
		/* Otherwise its first declaration takes the value and the later ones go. */
		list.values->elements[index] = vm_value_cell(value);
		vm_heap_barrier(realm->heap, &list.values->cell, value);
		list.priorities->elements[index] = vm_value_boolean(important);
		later = index + 1U;
		while (later < list.names->length) {
			present = vm_string_equal((const struct vm_string *)vm_value_as_cell(list.names->elements[later]), name);
			if (!present) {
				later++;
				continue;
			}

			/* A later declaration of it. */
			status = style_list_remove_at(realm, &list, later);
			if (status != 0)
				goto cleanup;
		}
	}

	/* Succeeded: the attribute holds the declarations, which the element keeps unless another change came in between. */
	status = style_write(realm, element, &list, &written);
	if (status == 0 && exact && element->inline_style_source == written)
		(void)style_cache_store(realm, element, &list, vm_value_cell(written), 1);

cleanup:
	/* The serialized attribute now owns the values; no caller root remains. */
	style_list_release(realm, &list);

roots_cleanup:
	/* Inputs leave the root set after every validation or mutation outcome. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Reports a failed validation or attribute update. */
	if (status != 0)
		return status;
	return 0;
}

/*
 * Removes every declaration of a property from an element's style, and
 * reports the value it had (the empty string when it had none).
 */
static int
style_remove(
	struct vm_realm *realm,
	struct dom_element *element,
	struct vm_string *name,
	vm_value *old_value)
{
	struct style_list list;
	struct vm_cell *old_root;
	struct vm_string *value;
	struct vm_cell *name_root;
	struct vm_string *written;
	uint32_t index;
	vm_value key;
	int present;
	int removed;
	int expanded;
	int exact;
	int decoration;
	int old_registered;
	int status;

	/* The requested property remains live while its declaration list is built. */
	name_root = &name->cell;
	status = vm_heap_add_root(realm->heap, &name_root);
	if (status != 0)
		return status;

	/* The declarations as they are. */
	status = style_read(realm, element, &list, 1, &exact, &key);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &name_root);
		return status;
	}

	/* The last removed value remains live until the mutation returns. */
	old_root = NULL;
	old_registered = 0;
	status = vm_heap_add_root(realm->heap, &old_root);
	if (status != 0)
		goto cleanup;
	old_registered = 1;
	status = bind_string(realm, "", old_value);
	if (status != 0)
		goto cleanup;
	old_root = vm_value_as_cell(*old_value);
	decoration = style_decoration_longhand(name);
	expanded = decoration;
	if (decoration) {
		status = style_decoration_expand(realm, &list);
		if (status != 0)
			goto cleanup;
	}

	/* A grid longhand comes out of a shorthand that sets it; a grid shorthand takes its longhands with it. */
	removed = 0;
	status = style_grid_expand(realm, &list, name, &expanded);
	if (status != 0)
		goto cleanup;
	status = style_grid_remove_covered(realm, &list, name, &removed);
	if (status != 0)
		goto cleanup;

	/* Each declaration of the property, the last one's value reported. */
	for (;;) {
		present = style_find(&list, name, &index);
		if (!present)
			break;
		/* The returned old value uses the same canonical view as its getter. */
		value = (struct vm_string *)vm_value_as_cell(list.values->elements[index]);
		status = style_canonical_factor(realm, name, value, &value);
		if (status != 0)
			goto cleanup;
		*old_value = vm_value_cell(value);
		old_root = &value->cell;
		status = style_list_remove_at(realm, &list, index);
		if (status != 0)
			goto cleanup;
		removed = 1;
	}

	/* Nothing removed leaves the attribute as it is, and the declarations (if they were not split) what the element keeps. */
	if (!removed) {
		if (!expanded && key != VM_VALUE_NULL)
			(void)style_cache_store(realm, element, &list, key, exact);
		goto cleanup;
	}

	/* Succeeded: the attribute holds the rest, which the element keeps unless another change came in between. */
	status = style_write(realm, element, &list, &written);
	if (status == 0 && exact && !expanded && element->inline_style_source == written)
		(void)style_cache_store(realm, element, &list, vm_value_cell(written), 1);

cleanup:
	/* The caller receives a value after the transient list is no longer used. */
	style_list_release(realm, &list);
	if (old_registered)
		vm_heap_remove_root(realm->heap, &old_root);
	vm_heap_remove_root(realm->heap, &name_root);
	if (status != 0)
		return status;
	return 0;
}

/* Makes three empty arrays for declarations. */
static int
style_list_create(
	struct vm_realm *realm,
	struct style_list *list)
{
	unsigned index;
	int status;

	/* Stable caller slots protect each unpublished array during every allocation. */
	list->names = NULL;
	list->values = NULL;
	list->priorities = NULL;
	list->rooted = 0;
	for (index = 0; index < 3U; index++) {
		list->roots[index] = NULL;
		status = vm_heap_add_root(realm->heap, &list->roots[index]);
		if (status != 0)
			goto failed;
		list->rooted++;
	}

	/* The names. */
	status = bind_array_create(realm, &list->names);
	if (status != 0)
		goto failed;
	list->roots[0] = &list->names->cell;

	/* The values. */
	status = bind_array_create(realm, &list->values);
	if (status != 0)
		goto failed;
	list->roots[1] = &list->values->cell;

	/* Succeeded: and the priorities. */
	status = bind_array_create(realm, &list->priorities);
	if (status != 0)
		goto failed;
	list->roots[2] = &list->priorities->cell;
	return 0;

failed:
	/* A failed list factory leaves no registered caller stack slots. */
	style_list_release(realm, list);
	return status;
}

/* Releases all collector roots held by one temporary declaration list. */
static void
style_list_release(
	struct vm_realm *realm,
	struct style_list *list)
{
	/* Only registered slots can be removed after partial construction. */
	while (list->rooted != 0U) {
		list->rooted--;
		vm_heap_remove_root(realm->heap, &list->roots[list->rooted]);
	}
}

/* Appends one declaration. */
static int
style_list_append(
	struct vm_realm *realm,
	struct style_list *list,
	struct vm_string *name,
	struct vm_string *value,
	int important)
{
	struct vm_cell *roots[2];
	vm_value at;
	unsigned registered;
	int status;

	/* Keep both new strings live until their arrays own them. */
	roots[0] = &name->cell;
	roots[1] = &value->cell;
	registered = 0;
	while (registered < 2U) {
		status = vm_heap_add_root(realm->heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
		registered++;
	}
	status = style_canonical_decoration_line(realm, name, value, &value);
	if (status != 0)
		goto cleanup;
	roots[1] = &value->cell;

	/* The place after the last. */
	at = vm_value_int32((int32_t)list->names->length);

	/* The name. */
	status = vm_object_define(realm->heap, list->names, at, vm_value_cell(name), VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* The value. */
	status = vm_object_define(realm->heap, list->values, at, vm_value_cell(value), VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* Succeeded: and the priority. */
	status = vm_object_define(realm->heap, list->priorities, at, vm_value_boolean(important), VM_PROPERTY_DEFAULT);

cleanup:
	/* The list now owns any installed string on both success and partial failure. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Reports a failed array insertion. */
	if (status != 0)
		return status;
	return 0;
}

/* Removes the declaration at a place, moving the later ones down. */
static int
style_list_remove_at(
	struct vm_realm *realm,
	struct style_list *list,
	uint32_t index)
{
	uint32_t at;
	uint32_t length;
	int status;

	/* Each later declaration one place down. */
	length = list->names->length;
	for (at = index; at + 1U < length; at++) {
		list->names->elements[at] = list->names->elements[at + 1U];
		list->values->elements[at] = list->values->elements[at + 1U];
		list->priorities->elements[at] = list->priorities->elements[at + 1U];
	}
	vm_heap_barrier_owner(realm->heap, &list->names->cell);
	vm_heap_barrier_owner(realm->heap, &list->values->cell);

	/* The names are one shorter. */
	status = vm_array_set_length(realm->heap, list->names, length - 1U);
	if (status != 0)
		return status;

	/* The values. */
	status = vm_array_set_length(realm->heap, list->values, length - 1U);
	if (status != 0)
		return status;

	/* Succeeded: and the priorities. */
	status = vm_array_set_length(realm->heap, list->priorities, length - 1U);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Keeps one declaration of each property, as the style sheet parser does:
 * an !important one wins over the others and then the last one wins.  The
 * ones kept stay in their order, but the !important ones go after the rest.
 */
static int
style_list_collapse(
	struct vm_realm *realm,
	struct style_list *list)
{
	const struct vm_string *name;
	const struct vm_string *other_name;
	vm_value *kept;
	uint32_t length;
	uint32_t count;
	uint32_t index;
	uint32_t other;
	int important;
	int other_important;
	int beaten;
	int same;
	int pass;
	int status;

	/* One declaration has nothing to win over. */
	length = list->names->length;
	if (length < 2U)
		return 0;

	/* The kept names, values and priorities, each a third of one buffer. */
	kept = calloc((size_t)length * 3U, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;

	/* The winners that are not !important, then the !important ones. */
	count = 0;
	for (pass = 0; pass < 2; pass++) {
		for (index = 0; index < length; index++) {
			important = vm_to_boolean(list->priorities->elements[index]) != 0;
			if (important != pass)
				continue;

			/* A declaration of the same property with a higher priority, or a later one with the same, beats it. */
			name = (const struct vm_string *)vm_value_as_cell(list->names->elements[index]);
			beaten = 0;
			for (other = 0; other < length && !beaten; other++) {
				other_name = (const struct vm_string *)vm_value_as_cell(list->names->elements[other]);
				same = vm_string_equal(other_name, name);
				if (!same || other == index)
					continue;
				other_important = vm_to_boolean(list->priorities->elements[other]) != 0;
				if (other_important > important)
					beaten = 1;
				else if (other_important == important && other > index)
					beaten = 1;
			}
			if (beaten)
				continue;

			/* The winner. */
			kept[count] = list->names->elements[index];
			kept[length + count] = list->values->elements[index];
			kept[length * 2U + count] = list->priorities->elements[index];
			count++;
		}
	}

	/* The winners in place of the declarations (nothing allocates until the arrays are shortened). */
	for (index = 0; index < count; index++) {
		list->names->elements[index] = kept[index];
		list->values->elements[index] = kept[length + index];
		list->priorities->elements[index] = kept[length * 2U + index];
	}
	free(kept);
	vm_heap_barrier_owner(realm->heap, &list->names->cell);
	vm_heap_barrier_owner(realm->heap, &list->values->cell);
	if (count == length)
		return 0;

	/* The names are as many as the winners. */
	status = vm_array_set_length(realm->heap, list->names, count);
	if (status != 0)
		return status;

	/* The values. */
	status = vm_array_set_length(realm->heap, list->values, count);
	if (status != 0)
		return status;

	/* Succeeded: and the priorities. */
	status = vm_array_set_length(realm->heap, list->priorities, count);
	if (status != 0)
		return status;
	return 0;
}

/* Frees the window's memory of the style engine's answers. */
void
bind_style_memo_release(
	struct bind_window *window)
{
	free(window->style_memo);
	window->style_memo = NULL;
}

/* Tells whether the style engine reads a property with a value. */
static int
style_valid(
	struct vm_realm *realm,
	const struct vm_string *name,
	const struct vm_string *value,
	int *valid)
{
	static const uint16_t colon = ':';
	struct bind_window *window;
	struct style_memo_entry *entry;
	struct wb_units text;
	uint32_t hash;
	size_t at;
	int status;

	/* The declaration's text. */
	wb_units_init(&text);
	status = vm_string_append_units(name, &text);
	if (status == 0)
		status = wb_units_append(&text, &colon, 1);
	if (status == 0)
		status = vm_string_append_units(value, &text);
	if (status != 0) {
		wb_units_release(&text);
		return status;
	}

	/* The answer the window's memo has for this declaration, or the engine's. */
	window = bind_window_of(realm);
	entry = NULL;
	if (window != NULL && text.length <= STYLE_MEMO_UNITS) {
		if (window->style_memo == NULL)
			window->style_memo = calloc(1, sizeof(*window->style_memo));
		if (window->style_memo != NULL) {
			hash = 2166136261U;
			for (at = 0; at < text.length; at++)
				hash = (hash ^ text.data[at]) * 16777619U;
			entry = &window->style_memo->entries[hash & (STYLE_MEMO_ENTRIES - 1U)];
			if (entry->length == text.length && entry->length != 0 &&
			    memcmp(entry->units, text.data, text.length * sizeof(uint16_t)) == 0) {
				*valid = entry->valid;
				wb_units_release(&text);
				return 0;
			}
		}
	}
	status = css_declaration_valid(realm->heap, text.data, text.length, valid);
	if (status == 0 && entry != NULL) {
		entry->length = (uint16_t)text.length;
		entry->valid = (uint8_t)(*valid != 0);
		memcpy(entry->units, text.data, text.length * sizeof(uint16_t));
	}
	wb_units_release(&text);
	if (status != 0)
		return status;

	/* Succeeded: the answer is in *valid. */
	return 0;
}

/* Identify the selected native longhand factor components without widening other property grammars. */
static int
style_factor_name(
	const struct vm_string *name)
{
	int same;

	/* The grow factor has one nonnegative numeric component. */
	same = vm_string_equal_ascii(name, "flex-grow");
	if (same)
		return 1;

	/* The shrink factor uses the same declared-number serialization. */
	same = vm_string_equal_ascii(name, "flex-shrink");
	if (!same)
		return 0;

	/* Succeeded: this is a selected factor longhand. */
	return 1;
}

/* Tells whether a property name begins with an ASCII prefix. */
static int
style_name_starts(
	const struct vm_string *name,
	const char *prefix)
{
	size_t length;
	size_t index;

	/* Each unit of the prefix. */
	length = strlen(prefix);
	if (name->length < length)
		return 0;
	for (index = 0; index < length; index++) {
		if (vm_string_at(name, index) != (unsigned char)prefix[index])
			return 0;
	}

	/* Succeeded: the name begins with it. */
	return 1;
}

/* Tells whether a property name ends with an ASCII suffix. */
static int
style_name_ends(
	const struct vm_string *name,
	const char *suffix)
{
	size_t length;
	size_t index;
	size_t offset;

	/* Each unit of the suffix against the name's last ones. */
	length = strlen(suffix);
	if (name->length < length)
		return 0;
	offset = name->length - length;
	for (index = 0; index < length; index++) {
		if (vm_string_at(name, offset + index) != (unsigned char)suffix[index])
			return 0;
	}

	/* Succeeded: the name ends with it. */
	return 1;
}

/* Build a canonical declared-number view while leaving exact native source values untouched. */
static int
style_canonical_factor(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units source;
	struct wb_units canonical;
	int factor;
	int handled;
	int status;

	/* Other properties, custom properties and nonnumeric grammar keep their existing representation. */
	*out = value;
	factor = style_factor_name(name);
	if (!factor)
		return 0;
	wb_units_init(&source);
	wb_units_init(&canonical);
	status = vm_string_append_units(value, &source);
	if (status != 0)
		goto cleanup;
	status = css_number_serialize(source.data, source.length, &canonical, &handled);
	if (status != 0)
		goto cleanup;
	if (handled) {
		*out = vm_string_from_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
	}

cleanup:
	/* No tokenizer or formatting buffer borrows VM string storage after returning. */
	wb_units_release(&canonical);
	wb_units_release(&source);
	if (status != 0)
		return status;

	/* Succeeded: the caller receives a new view or the original untouched component. */
	return 0;
}

/* Puts the valid plain grid-auto-flow keywords in their canonical order. */
static int
style_canonical_grid_auto_flow(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units source;
	const char *canonical;
	char word[7];
	size_t index;
	size_t length;
	int column;
	int dense;
	int status;

	*out = value;
	if (!vm_string_equal_ascii(name, "grid-auto-flow"))
		return 0;
	wb_units_init(&source);
	status = vm_string_append_units(value, &source);
	if (status != 0) {
		wb_units_release(&source);
		return status;
	}
	column = 0;
	dense = 0;
	index = 0;
	while (index < source.length) {
		while (index < source.length && style_is_space(source.data[index]))
			index++;
		if (index == source.length)
			break;
		length = 0;
		while (index < source.length && !style_is_space(source.data[index])) {
			if (length >= sizeof(word) - 1U || source.data[index] > 127U) {
				wb_units_release(&source);
				return 0;
			}
			word[length] = (char)source.data[index];
			if (word[length] >= 'A' && word[length] <= 'Z')
				word[length] = (char)(word[length] + 0x20);
			length++;
			index++;
		}
		word[length] = '\0';
		if (strcmp(word, "column") == 0)
			column = 1;
		else if (strcmp(word, "dense") == 0)
			dense = 1;
		else if (strcmp(word, "row") != 0) {
			/* Escaped identifiers and CSS-wide values retain their spelling. */
			wb_units_release(&source);
			return 0;
		}
	}
	wb_units_release(&source);
	canonical = "row";
	if (column)
		canonical = dense ? "column dense" : "column";
	else if (dense)
		canonical = "dense";
	*out = vm_atom_from_ascii(realm->heap, canonical);
	if (*out == NULL)
		return ENOMEM;
	return 0;
}

/* Omits empty Grid line-name groups from an already validated inline style value. */
static int
style_canonical_grid_empty_lines(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units source;
	struct wb_units canonical;
	size_t index;
	size_t closing;
	size_t next;
	uint16_t space;
	int changed;
	int status;

	*out = value;
	if (!vm_string_equal_ascii(name, "grid-template-columns") &&
	    !vm_string_equal_ascii(name, "grid-template-rows"))
		return 0;
	wb_units_init(&source);
	status = vm_string_append_units(value, &source);
	if (status != 0) {
		wb_units_release(&source);
		return status;
	}

	/* A subgrid's empty groups are lines of their own. */
	if (source.length >= 7U && source.data[0] == 's' && source.data[1] == 'u' && source.data[2] == 'b' &&
	    source.data[3] == 'g' && source.data[4] == 'r' && source.data[5] == 'i' && source.data[6] == 'd') {
		wb_units_release(&source);
		return 0;
	}
	wb_units_init(&canonical);
	space = ' ';
	changed = 0;
	index = 0;
	while (index < source.length) {
		/* An empty group may contain whitespace but no line name. */
		if (source.data[index] == '[') {
			closing = index + 1U;
			while (closing < source.length && style_is_space(source.data[closing]))
				closing++;
			if (closing < source.length && source.data[closing] == ']') {
				changed = 1;
				while (canonical.length != 0U && style_is_space(canonical.data[canonical.length - 1U]))
					canonical.length--;
				next = closing + 1U;
				while (next < source.length && style_is_space(source.data[next]))
					next++;
				if (canonical.length != 0U && next < source.length && source.data[next] != ')') {
					status = wb_units_append(&canonical, &space, 1U);
					if (status != 0)
						goto cleanup;
				}
				index = next;
				continue;
			}
		}
		status = wb_units_append(&canonical, source.data + index, 1U);
		if (status != 0)
			goto cleanup;
		index++;
	}
	if (changed) {
		*out = vm_string_from_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}

cleanup:
	wb_units_release(&canonical);
	wb_units_release(&source);
	return status;
}

/* Canonicalizes grid placement and grid-template-areas values from their parsed form (the engine writes them). */
static int
style_canonical_grid_placement(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	static const uint16_t colon = ':';
	struct wb_units text;
	struct wb_units canonical;
	int handled;
	int status;

	/* The value as it is unless the engine writes it, which it does only for grid and grid-*. */
	*out = value;
	if (!vm_string_equal_ascii(name, "grid") && !style_name_starts(name, "grid-"))
		return 0;

	/* The declaration's text. */
	wb_units_init(&text);
	status = vm_string_append_units(name, &text);
	if (status == 0)
		status = wb_units_append(&text, &colon, 1);
	if (status == 0)
		status = vm_string_append_units(value, &text);
	if (status != 0) {
		wb_units_release(&text);
		return status;
	}

	/* The engine's canonical text, for the properties it writes. */
	wb_units_init(&canonical);
	status = css_grid_declaration_serialize(realm->heap, text.data, text.length, &canonical, &handled);
	wb_units_release(&text);
	if (status != 0) {
		wb_units_release(&canonical);
		return status;
	}

	/* The canonical value as a string. */
	if (handled) {
		*out = vm_string_from_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL) {
			wb_units_release(&canonical);
			return ENOMEM;
		}
	}
	wb_units_release(&canonical);

	/* Succeeded: *out is the value to keep. */
	return 0;
}

/* Canonicalizes parsed decoration keywords and the complete shorthand. */
static int
style_canonical_decoration_line(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units source;
	struct wb_units canonical;
	struct wb_units parts[4];
	size_t index;
	int shorthand;
	int lines;
	int status;

	*out = value;
	shorthand = vm_string_equal_ascii(name, "text-decoration");
	if (!shorthand && !vm_string_equal_ascii(name, "text-decoration-line"))
		return 0;
	wb_units_init(&source);
	status = vm_string_append_units(value, &source);
	if (status != 0) {
		wb_units_release(&source);
		return status;
	}
	wb_units_init(&canonical);
	if (shorthand) {
		for (index = 0U; index < 4U; index++)
			wb_units_init(&parts[index]);
		status = css_decoration_shorthand_serialize(source.data, source.length,
		    &canonical, &parts[0], &parts[1], &parts[2], &parts[3]);
		for (index = 0U; index < 4U; index++)
			wb_units_release(&parts[index]);
	} else {
		status = css_decoration_line_parse(source.data, source.length, &lines);
		if (status == 0)
			status = css_decoration_line_serialize(lines, &canonical);
	}
	wb_units_release(&source);
	if (status == EINVAL) {
		wb_units_release(&canonical);
		return 0;
	}
	if (status != 0) {
		wb_units_release(&canonical);
		return status;
	}
	*out = vm_string_from_units(realm->heap, canonical.data, canonical.length);
	wb_units_release(&canonical);
	if (*out == NULL)
		return ENOMEM;
	return 0;
}

/* Splits a stored decoration shorthand through the production CSS parser. */
static int
style_decoration_parts(const struct vm_string *value, struct wb_units parts[5])
{
	struct wb_units source;
	size_t index;
	int status;

	wb_units_init(&source);
	for (index = 0U; index < 5U; index++)
		wb_units_init(&parts[index]);
	status = vm_string_append_units(value, &source);
	if (status == 0 &&
	    (vm_string_equal_ascii(value, "inherit") || vm_string_equal_ascii(value, "initial") ||
	    vm_string_equal_ascii(value, "unset") || vm_string_equal_ascii(value, "revert") ||
	    vm_string_equal_ascii(value, "revert-layer"))) {
		for (index = 0U; index < 5U; index++) {
			status = wb_units_append(&parts[index], source.data, source.length);
			if (status != 0)
				break;
		}
	} else if (status == 0) {
		status = css_decoration_shorthand_serialize(source.data, source.length,
		    &parts[0], &parts[1], &parts[2], &parts[3], &parts[4]);
	}
	wb_units_release(&source);
	return status;
}

/* The four longhands of text-decoration have stable positions in the parser result. */
static int
style_decoration_longhand(const struct vm_string *name)
{
	if (vm_string_equal_ascii(name, "text-decoration-line"))
		return 1;
	if (vm_string_equal_ascii(name, "text-decoration-thickness"))
		return 2;
	if (vm_string_equal_ascii(name, "text-decoration-style"))
		return 3;
	if (vm_string_equal_ascii(name, "text-decoration-color"))
		return 4;
	return 0;
}

/* Reads a longhand from a shorthand that has not yet been expanded. */
static int
style_decoration_get(
	struct vm_realm *realm,
	const struct style_list *list,
	const struct vm_string *name,
	vm_value *result,
	int *present)
{
	struct wb_units parts[5];
	struct vm_string *value;
	size_t index;
	size_t part;
	int status;

	*present = 0;
	part = (size_t)style_decoration_longhand(name);
	if (part == 0U)
		return 0;
	for (index = 0U; index < list->names->length; index++) {
		value = (struct vm_string *)vm_value_as_cell(list->names->elements[index]);
		if (vm_string_equal_ascii(value, "text-decoration"))
			break;
	}
	if (index == list->names->length)
		return 0;
	value = (struct vm_string *)vm_value_as_cell(list->values->elements[index]);
	status = style_decoration_parts(value, parts);
	if (status == 0) {
		value = vm_string_from_units(realm->heap, parts[part].data, parts[part].length);
		if (value == NULL)
			status = ENOMEM;
		else {
			*result = vm_value_cell(value);
			*present = 1;
		}
	}
	for (index = 0U; index < 5U; index++)
		wb_units_release(&parts[index]);
	return status;
}

/* Replaces a shorthand with its longhands before a longhand mutation. */
static int
style_decoration_expand(struct vm_realm *realm, struct style_list *list)
{
	static const char *const names[4] = {
		"text-decoration-line", "text-decoration-thickness",
		"text-decoration-style", "text-decoration-color"
	};
	struct wb_units parts[5];
	struct vm_string *name;
	struct vm_string *value;
	struct vm_cell *name_root;
	size_t index;
	size_t part;
	int important;
	int status;

	for (index = 0U; index < list->names->length; index++) {
		name = (struct vm_string *)vm_value_as_cell(list->names->elements[index]);
		if (vm_string_equal_ascii(name, "text-decoration"))
			break;
	}
	if (index == list->names->length)
		return 0;
	value = (struct vm_string *)vm_value_as_cell(list->values->elements[index]);
	important = vm_to_boolean(list->priorities->elements[index]);
	status = style_decoration_parts(value, parts);
	if (status != 0)
		goto cleanup;
	status = style_list_remove_at(realm, list, (uint32_t)index);
	if (status != 0)
		goto cleanup;
	for (part = 0U; part < 4U; part++) {
		name = vm_atom_from_ascii(realm->heap, names[part]);
		if (name == NULL) {
			status = ENOMEM;
			goto cleanup;
		}
		name_root = &name->cell;
		status = vm_heap_add_root(realm->heap, &name_root);
		if (status != 0)
			goto cleanup;
		value = vm_string_from_units(realm->heap, parts[part + 1U].data, parts[part + 1U].length);
		if (value == NULL)
			status = ENOMEM;
		else
			status = style_list_append(realm, list, name, value, important);
		vm_heap_remove_root(realm->heap, &name_root);
		if (status != 0)
			goto cleanup;
	}

cleanup:
	for (index = 0U; index < 5U; index++)
		wb_units_release(&parts[index]);
	return status;
}

/*
 * Tells whether a grid shorthand sets a property: one of its longhands, or
 * a smaller grid shorthand all of whose longhands it sets.
 */
static int
style_grid_covers(
	const struct vm_string *shorthand,
	const struct vm_string *name)
{
	const char *const *longhands;
	const char *const *inner;
	size_t index;
	size_t at;
	int found;

	/* The shorthand's longhands. */
	longhands = style_shorthand_longhands(shorthand);
	if (longhands == NULL || vm_string_equal(shorthand, name))
		return 0;

	/* One of them. */
	for (index = 0; longhands[index] != NULL; index++) {
		if (vm_string_equal_ascii(name, longhands[index]))
			return 1;
	}

	/* A shorthand inside it. */
	inner = style_shorthand_longhands(name);
	if (inner == NULL)
		return 0;
	for (index = 0; inner[index] != NULL; index++) {
		found = 0;
		for (at = 0; longhands[at] != NULL; at++) {
			if (strcmp(inner[index], longhands[at]) == 0)
				found = 1;
		}
		if (!found)
			return 0;
	}

	/* Succeeded: every longhand of it is the shorthand's. */
	return 1;
}

/* The longhands of a grid or flex shorthand (NULL for another property). */
static const char *const *
style_shorthand_longhands(
	const struct vm_string *name)
{
	const char *const *longhands;
	uint16_t first;

	/* The shorthands begin with g (grid), f (flex) or p (position-try). */
	if (name->length == 0)
		return NULL;
	first = vm_string_at(name, 0);
	if (first != 'g' && first != 'f' && first != 'p')
		return NULL;

	/* A grid shorthand, else a flex one, else position-try. */
	longhands = css_grid_shorthand_longhands(name);
	if (longhands == NULL)
		longhands = css_flex_shorthand_longhands(name);
	if (longhands == NULL)
		longhands = css_anchor_shorthand_longhands(name);
	return longhands;
}

/* Writes the value a flex or flex-flow declaration gives one of its longhands. */
static int
style_flex_part(
	struct vm_realm *realm,
	const struct vm_string *shorthand,
	struct vm_string *value,
	const char *longhand,
	struct vm_string **part)
{
	const char *const *longhands;
	struct wb_units canonical;
	struct wb_units parts[3];
	size_t index;
	int found;
	int status;

	/* The parts. */
	wb_units_init(&canonical);
	for (index = 0; index < 3U; index++)
		wb_units_init(&parts[index]);
	status = css_flex_shorthand_parts(shorthand, value, &canonical, parts, &found);

	/* The longhand's. */
	longhands = css_flex_shorthand_longhands(shorthand);
	for (index = 0; status == 0 && found && longhands[index] != NULL; index++) {
		if (strcmp(longhands[index], longhand) != 0)
			continue;
		*part = vm_string_from_units(realm->heap, parts[index].data, parts[index].length);
		if (*part == NULL)
			status = ENOMEM;
		break;
	}
	wb_units_release(&canonical);
	for (index = 0; index < 3U; index++)
		wb_units_release(&parts[index]);
	return status;
}

/* Puts a flex or flex-flow value in its canonical form (another property's as it is). */
static int
style_canonical_flex(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units canonical;
	struct wb_units parts[3];
	size_t index;
	int found;
	int status;

	/* Only the flex shorthands, and not a CSS-wide keyword. */
	*out = value;
	if (css_flex_shorthand_longhands(name) == NULL || style_wide_keyword(value))
		return 0;

	/* The canonical text. */
	wb_units_init(&canonical);
	for (index = 0; index < 3U; index++)
		wb_units_init(&parts[index]);
	status = css_flex_shorthand_parts(name, value, &canonical, parts, &found);
	if (status == 0 && found) {
		*out = vm_string_from_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	for (index = 0; index < 3U; index++)
		wb_units_release(&parts[index]);
	return status;
}

/* Puts overflow in its canonical form: one keyword when the two are the same. */
static int
style_canonical_overflow(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units source;
	size_t split;
	size_t index;
	int status;

	/* Only overflow, and not a CSS-wide keyword. */
	*out = value;
	if (!vm_string_equal_ascii(name, "overflow") || style_wide_keyword(value))
		return 0;

	/* The text, trimmed. */
	wb_units_init(&source);
	status = vm_string_append_units(value, &source);
	if (status != 0) {
		wb_units_release(&source);
		return status;
	}
	while (source.length != 0U && style_is_space(source.data[source.length - 1U]))
		source.length--;

	/* Two words that are the same make one. */
	split = 0;
	for (index = 0; index < source.length; index++) {
		if (style_is_space(source.data[index])) {
			split = index;
			break;
		}
	}
	if (split != 0U) {
		index = split;
		while (index < source.length && style_is_space(source.data[index]))
			index++;
		if (source.length - index == split && memcmp(source.data, source.data + index, split * sizeof(uint16_t)) == 0) {
			*out = vm_string_from_units(realm->heap, source.data, split);
			if (*out == NULL)
				status = ENOMEM;
		}
	}
	wb_units_release(&source);
	return status;
}

/* Takes the comments out of a value (and the space around it), unless it holds a string. */
static int
style_canonical_comments(
	struct vm_realm *realm,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units source;
	struct wb_units canonical;
	size_t index;
	size_t end;
	int changed;
	int status;

	/* A value without a comment is as it is. */
	*out = value;
	wb_units_init(&source);
	status = vm_string_append_units(value, &source);
	if (status != 0) {
		wb_units_release(&source);
		return status;
	}
	changed = 0;
	for (index = 0; index + 1U < source.length; index++) {
		if (source.data[index] == '/' && source.data[index + 1U] == '*')
			changed = 1;
	}
	for (index = 0; index < source.length; index++) {
		if (source.data[index] == '"' || source.data[index] == '\'' || source.data[index] == '\\' || source.data[index] == '(')
			changed = 0;
	}
	if (!changed) {
		wb_units_release(&source);
		return 0;
	}

	/* Each comment replaced by nothing. */
	wb_units_init(&canonical);
	index = 0;
	while (index < source.length) {
		if (index + 1U < source.length && source.data[index] == '/' && source.data[index + 1U] == '*') {
			end = index + 2U;
			while (end + 1U < source.length && !(source.data[end] == '*' && source.data[end + 1U] == '/'))
				end++;
			index = end + 2U;
			continue;
		}
		if (style_is_space(source.data[index]) && canonical.length != 0U && style_is_space(canonical.data[canonical.length - 1U])) {
			index++;
			continue;
		}
		status = wb_units_append(&canonical, source.data + index, 1U);
		if (status != 0)
			goto cleanup;
		index++;
	}

	/* The space the comment left at an end goes. */
	while (canonical.length != 0U && style_is_space(canonical.data[canonical.length - 1U]))
		canonical.length--;
	*out = vm_string_from_units(realm->heap, canonical.data, canonical.length);
	if (*out == NULL)
		status = ENOMEM;

cleanup:
	wb_units_release(&canonical);
	wb_units_release(&source);
	return status;
}

/* Puts a value of the anchor positioning properties in its canonical form (another property's as it is). */
static int
style_canonical_anchor(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units canonical;
	size_t at;
	int handled;
	int status;

	/* Other than the position-* properties, only a function's arguments are reordered. */
	*out = value;
	if (!style_name_starts(name, "position-") ||
	    (!vm_string_equal_ascii(name, "position-try") && !vm_string_equal_ascii(name, "position-try-fallbacks") &&
	    !vm_string_equal_ascii(name, "position-visibility") && !vm_string_equal_ascii(name, "position-area"))) {
		for (at = 0; at < value->length; at++) {
			if (vm_string_at(value, at) == '(')
				break;
		}
		if (at == value->length)
			return 0;
	}

	/* Not a CSS-wide keyword. */
	if (style_wide_keyword(value))
		return 0;

	/* The canonical text. */
	wb_units_init(&canonical);
	status = css_anchor_canonical(realm->heap, name, value, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_from_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	return status;
}

/* Puts a filter list in its canonical form (another property's value as it is). */
static int
style_canonical_filter(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units canonical;
	int handled;
	int status;

	*out = value;
	if (!style_name_ends(name, "filter"))
		return 0;
	if (style_wide_keyword(value))
		return 0;
	wb_units_init(&canonical);
	status = css_filter_canonical(name, value, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_from_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	return status;
}

/* Tells whether a value is a CSS-wide keyword, which every longhand of a shorthand takes. */
static int
style_wide_keyword(
	const struct vm_string *value)
{
	/* The keywords. */
	return vm_string_equal_ascii(value, "inherit") || vm_string_equal_ascii(value, "initial") ||
	    vm_string_equal_ascii(value, "unset") || vm_string_equal_ascii(value, "revert") ||
	    vm_string_equal_ascii(value, "revert-layer");
}

/* Writes the value a grid shorthand's declaration gives one of its longhands. */
static int
style_grid_part(
	struct vm_realm *realm,
	const struct vm_string *shorthand,
	struct vm_string *value,
	const char *longhand,
	struct vm_string **part)
{
	struct wb_units out;
	int found;
	int status;

	/* A CSS-wide keyword is every longhand's. */
	*part = NULL;
	if (style_wide_keyword(value)) {
		*part = value;
		return 0;
	}

	/* A flex shorthand's part. */
	if (css_flex_shorthand_longhands(shorthand) != NULL)
		return style_flex_part(realm, shorthand, value, longhand, part);

	/* position-try's part. */
	if (css_anchor_shorthand_longhands(shorthand) != NULL) {
		wb_units_init(&out);
		status = css_anchor_shorthand_part(realm->heap, value, longhand, &out, &found);
		if (status == 0 && found) {
			*part = vm_string_from_units(realm->heap, out.data, out.length);
			if (*part == NULL)
				status = ENOMEM;
		}
		wb_units_release(&out);
		return status;
	}

	/* Otherwise the grid shorthand's part. */
	wb_units_init(&out);
	status = css_grid_shorthand_part(realm->heap, shorthand, value, longhand, &out, &found);
	if (status == 0 && found) {
		*part = vm_string_from_units(realm->heap, out.data, out.length);
		if (*part == NULL)
			status = ENOMEM;
	}
	wb_units_release(&out);
	return status;
}

/* A box shorthand: its name, how many values it takes and the longhands they set (a four-sided one top, right, bottom, left). */
struct style_box_shorthand {
	const char *name;
	int sides;
	const char *longhands[4];
};

/* The shorthands of the sides of a box. */
static const struct style_box_shorthand style_box_shorthands[] = {
	{ "margin", 4, { "margin-top", "margin-right", "margin-bottom", "margin-left" } },
	{ "padding", 4, { "padding-top", "padding-right", "padding-bottom", "padding-left" } },
	{ "inset", 4, { "top", "right", "bottom", "left" } },
	{ "border-width", 4, { "border-top-width", "border-right-width", "border-bottom-width", "border-left-width" } },
	{ "border-style", 4, { "border-top-style", "border-right-style", "border-bottom-style", "border-left-style" } },
	{ "border-color", 4, { "border-top-color", "border-right-color", "border-bottom-color", "border-left-color" } },
	{ "margin-inline", 2, { "margin-inline-start", "margin-inline-end", NULL, NULL } },
	{ "margin-block", 2, { "margin-block-start", "margin-block-end", NULL, NULL } },
	{ "padding-inline", 2, { "padding-inline-start", "padding-inline-end", NULL, NULL } },
	{ "padding-block", 2, { "padding-block-start", "padding-block-end", NULL, NULL } },
	{ "inset-inline", 2, { "inset-inline-start", "inset-inline-end", NULL, NULL } },
	{ "inset-block", 2, { "inset-block-start", "inset-block-end", NULL, NULL } },
	{ "border-inline-width", 2, { "border-inline-start-width", "border-inline-end-width", NULL, NULL } },
	{ "border-block-width", 2, { "border-block-start-width", "border-block-end-width", NULL, NULL } },
	{ "border-inline-style", 2, { "border-inline-start-style", "border-inline-end-style", NULL, NULL } },
	{ "border-block-style", 2, { "border-block-start-style", "border-block-end-style", NULL, NULL } },
	{ "border-inline-color", 2, { "border-inline-start-color", "border-inline-end-color", NULL, NULL } },
	{ "border-block-color", 2, { "border-block-start-color", "border-block-end-color", NULL, NULL } },
	{ NULL, 0, { NULL, NULL, NULL, NULL } }
};

/* The sides a border shorthand (one to three components: width, style, color) sets, with the side names it takes. */
static const char *const style_border_sides[][6] = {
	{ "border", "top", "right", "bottom", "left", NULL },
	{ "border-top", "top", NULL, NULL, NULL, NULL },
	{ "border-right", "right", NULL, NULL, NULL, NULL },
	{ "border-bottom", "bottom", NULL, NULL, NULL, NULL },
	{ "border-left", "left", NULL, NULL, NULL, NULL },
	{ "border-inline", "inline-start", "inline-end", NULL, NULL, NULL },
	{ "border-block", "block-start", "block-end", NULL, NULL, NULL },
	{ "border-inline-start", "inline-start", NULL, NULL, NULL, NULL },
	{ "border-inline-end", "inline-end", NULL, NULL, NULL, NULL },
	{ "border-block-start", "block-start", NULL, NULL, NULL, NULL },
	{ "border-block-end", "block-end", NULL, NULL, NULL, NULL },
	{ NULL, NULL, NULL, NULL, NULL, NULL }
};

/* Cuts a value into its top-level components (spaces outside parentheses and quotes). */
static int
style_box_split(
	char *text,
	char **parts,
	int limit)
{
	int count;
	int depth;
	char quote;
	char *at;

	count = 0;
	depth = 0;
	quote = '\0';
	at = text;
	while (*at != '\0') {
		while (*at == ' ' || *at == '\t' || *at == '\n')
			at++;
		if (*at == '\0')
			break;
		if (count >= limit)
			return -1;
		parts[count++] = at;
		while (*at != '\0' && (depth > 0 || quote != '\0' || (*at != ' ' && *at != '\t' && *at != '\n'))) {
			if (quote != '\0') {
				if (*at == quote)
					quote = '\0';
			} else if (*at == '"' || *at == '\'') {
				quote = *at;
			} else if (*at == '(') {
				depth++;
			} else if (*at == ')') {
				depth--;
			}
			at++;
		}
		if (*at != '\0')
			*at++ = '\0';
	}
	return count;
}

/* Tells which part of a border a component is: 0 width, 1 style, 2 color. */
static int
style_box_border_part(
	const char *word)
{
	static const char *const styles[] = { "none", "hidden", "dotted", "dashed", "solid", "double", "groove", "ridge", "inset", "outset", NULL };
	size_t index;

	for (index = 0; styles[index] != NULL; index++) {
		if (strcmp(word, styles[index]) == 0)
			return 1;
	}
	if (strcmp(word, "thin") == 0 || strcmp(word, "medium") == 0 || strcmp(word, "thick") == 0)
		return 0;
	if ((word[0] >= '0' && word[0] <= '9') || word[0] == '.' || word[0] == '+' || word[0] == '-' || strncmp(word, "calc(", 5U) == 0)
		return 0;
	return 2;
}

/* Reads a longhand of a box shorthand (margin, border-inline-width, border-top and the like) from the last one that sets it. */
static int
style_box_get(
	struct vm_realm *realm,
	const struct style_list *list,
	const struct vm_string *name,
	vm_value *result,
	int *present)
{
	struct wb_buffer want;
	struct wb_buffer text;
	char *parts[8];
	const char *answer;
	const char *tail;
	char longhand[STYLE_NAME_MAX];
	char value[STYLE_NAME_MAX * 4];
	size_t index;
	size_t family;
	size_t side;
	size_t length;
	int count;
	int slot;
	int found;
	int each;
	int status;

	*present = 0;
	if (name->length >= sizeof(longhand) || name->length < 3U)
		return 0;
	for (index = 0; index < name->length; index++)
		longhand[index] = (char)vm_string_at(name, index);
	longhand[name->length] = '\0';

	/* The last shorthand in the list that covers the longhand. */
	answer = NULL;
	wb_buffer_init(&want);
	wb_buffer_init(&text);
	for (index = list->names->length; index > 0 && answer == NULL; index--) {
		const struct vm_string *shorthand;
		char shortname[STYLE_NAME_MAX];
		size_t at;

		shorthand = (const struct vm_string *)vm_value_as_cell(list->names->elements[index - 1U]);
		if (shorthand->length >= sizeof(shortname))
			continue;
		for (at = 0; at < shorthand->length; at++)
			shortname[at] = (char)vm_string_at(shorthand, at);
		shortname[shorthand->length] = '\0';

		/* The source text of the declaration. */
		found = 0;
		slot = -1;
		for (family = 0; style_box_shorthands[family].name != NULL && !found; family++) {
			if (strcmp(style_box_shorthands[family].name, shortname) != 0)
				continue;
			for (side = 0; side < (size_t)style_box_shorthands[family].sides; side++) {
				if (strcmp(style_box_shorthands[family].longhands[side], longhand) == 0) {
					found = 1;
					slot = (int)side;
					break;
				}
			}
			if (found)
				break;
		}

		/* A border shorthand of one side is the value of the border shorthand of several sides that sets it. */
		if (!found) {
			static const char *const covers[][2] = {
				{ "border", "border-top" }, { "border", "border-right" }, { "border", "border-bottom" }, { "border", "border-left" },
				{ "border", "border-inline" }, { "border", "border-block" },
				{ "border", "border-inline-start" }, { "border", "border-inline-end" }, { "border", "border-block-start" }, { "border", "border-block-end" },
				{ "border-inline", "border-inline-start" }, { "border-inline", "border-inline-end" },
				{ "border-block", "border-block-start" }, { "border-block", "border-block-end" },
				{ NULL, NULL }
			};
			size_t at2;

			for (at2 = 0; covers[at2][0] != NULL; at2++) {
				if (strcmp(covers[at2][0], shortname) == 0 && strcmp(covers[at2][1], longhand) == 0) {
					found = 4;
					break;
				}
			}
		}
		if (found == 4) {
			wb_buffer_release(&text);
			wb_buffer_init(&text);
			status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(list->values->elements[index - 1U]), &text);
			if (status != 0) {
				wb_buffer_release(&want);
				wb_buffer_release(&text);
				return status;
			}
			length = text.length < sizeof(value) - 1U ? text.length : sizeof(value) - 1U;
			memcpy(value, wb_buffer_string(&text), length);
			value[length] = '\0';
			answer = value;
			break;
		}

		/* A border shorthand: its sides' width, style and color. */
		if (!found) {
			size_t kind;

			for (family = 0; style_border_sides[family][0] != NULL && !found; family++) {
				if (strcmp(style_border_sides[family][0], shortname) != 0)
					continue;
				for (side = 1; side < 6U && style_border_sides[family][side] != NULL && !found; side++) {
					for (kind = 0; kind < 3U; kind++) {
						static const char *const suffix[3] = { "width", "style", "color" };
						char expect[STYLE_NAME_MAX];

						snprintf(expect, sizeof(expect), "border-%s-%s", style_border_sides[family][side], suffix[kind]);
						if (strcmp(expect, longhand) == 0) {
							found = 2;
							slot = (int)kind;
							break;
						}
					}
				}
				break;
			}
			if (found == 2)
				found = 3;
		}
		if (!found)
			continue;

		/* Its value, cut into components. */
		wb_buffer_release(&text);
		wb_buffer_init(&text);
		status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(list->values->elements[index - 1U]), &text);
		if (status != 0) {
			wb_buffer_release(&want);
			wb_buffer_release(&text);
			return status;
		}
		length = text.length < sizeof(value) - 1U ? text.length : sizeof(value) - 1U;
		memcpy(value, wb_buffer_string(&text), length);
		value[length] = '\0';
		count = style_box_split(value, parts, 8);
		if (count < 1)
			continue;

		/* A CSS-wide keyword is every longhand's. */
		if (count == 1 && (strcmp(parts[0], "inherit") == 0 || strcmp(parts[0], "initial") == 0 ||
		    strcmp(parts[0], "unset") == 0 || strcmp(parts[0], "revert") == 0)) {
			answer = parts[0];
			break;
		}
		if (found == 1 && style_box_shorthands[family].sides == 4) {
			if (count > 4)
				continue;
			if (slot == 0)
				answer = parts[0];
			else if (slot == 1)
				answer = count >= 2 ? parts[1] : parts[0];
			else if (slot == 2)
				answer = count >= 3 ? parts[2] : parts[0];
			else
				answer = count == 4 ? parts[3] : (count >= 2 ? parts[1] : parts[0]);
		} else if (found == 1) {
			if (count > 2)
				continue;
			answer = (slot == 1 && count >= 2) ? parts[1] : parts[0];
		} else {
			/* width, style, color in any order; what is missing is the initial value. */
			tail = longhand + strlen(longhand);
			if (strlen(longhand) >= 5U && strcmp(tail - 5U, "width") == 0)
				slot = 0;
			else if (strlen(longhand) >= 5U && strcmp(tail - 5U, "style") == 0)
				slot = 1;
			else
				slot = 2;
			answer = slot == 0 ? "medium" : (slot == 1 ? "none" : "currentcolor");
			for (each = 0; each < count; each++) {
				if (style_box_border_part(parts[each]) == slot) {
					answer = parts[each];
					break;
				}
			}
		}
		if (answer != NULL)
			break;
	}
	if (answer != NULL) {
		status = bind_string(realm, answer, result);
		if (status == 0)
			*present = 1;
	} else {
		status = 0;
	}
	wb_buffer_release(&want);
	wb_buffer_release(&text);
	return status;
}

/* Reads a grid longhand from the last grid shorthand that sets it. */
static int
style_grid_get(
	struct vm_realm *realm,
	const struct style_list *list,
	const struct vm_string *name,
	vm_value *result,
	int *present)
{
	struct vm_string *shorthand;
	struct vm_string *part;
	char longhand[STYLE_NAME_MAX];
	size_t index;
	size_t found;
	int status;

	/* The last shorthand that sets the longhand. */
	*present = 0;
	if (name->length >= sizeof(longhand) || name->length < 5U)
		return 0;
	for (index = 0; index < name->length; index++)
		longhand[index] = (char)vm_string_at(name, index);
	longhand[name->length] = '\0';
	if (strncmp(longhand, "grid-", 5U) != 0 && strncmp(longhand, "flex-", 5U) != 0 &&
	    strncmp(longhand, "position-try-", 13U) != 0)
		return 0;
	found = list->names->length;
	for (index = 0; index < list->names->length; index++) {
		shorthand = (struct vm_string *)vm_value_as_cell(list->names->elements[index]);
		if (style_grid_covers(shorthand, name))
			found = index;
	}
	if (found == list->names->length)
		return 0;

	/* Its part. */
	shorthand = (struct vm_string *)vm_value_as_cell(list->names->elements[found]);
	status = style_grid_part(realm, shorthand, (struct vm_string *)vm_value_as_cell(list->values->elements[found]),
	    longhand, &part);
	if (status != 0 || part == NULL)
		return status;

	/* Succeeded: the longhand's value. */
	*result = vm_value_cell(part);
	*present = 1;
	return 0;
}

/*
 * Replaces the grid shorthands that set a longhand with their longhands
 * before the longhand changes (one that cannot be split stays as it is).
 */
static int
style_grid_expand(
	struct vm_realm *realm,
	struct style_list *list,
	const struct vm_string *name,
	int *expanded)
{
	const char *const *longhands;
	struct vm_string *shorthand;
	struct vm_string *value;
	struct vm_string *parts[8];
	struct vm_string *atom;
	struct vm_cell *roots[10];
	size_t index;
	size_t count;
	size_t rooted;
	size_t part;
	int important;
	int status;

	/* A grid longhand (or smaller shorthand) only, which is named like the shorthands' longhands are. */
	if (vm_string_equal_ascii(name, "grid") || name->length < 5U)
		return 0;
	if (!style_name_starts(name, "grid-") && !style_name_starts(name, "flex-") && !style_name_starts(name, "position-try-"))
		return 0;
	index = 0;
	status = 0;
	while (index < list->names->length && status == 0) {
		shorthand = (struct vm_string *)vm_value_as_cell(list->names->elements[index]);
		if (!style_grid_covers(shorthand, name)) {
			index++;
			continue;
		}

		/* Every part, kept alive while the list changes. */
		longhands = style_shorthand_longhands(shorthand);
		value = (struct vm_string *)vm_value_as_cell(list->values->elements[index]);
		important = vm_to_boolean(list->priorities->elements[index]);
		rooted = 0;
		for (count = 0; longhands[count] != NULL && status == 0; count++) {
			status = style_grid_part(realm, shorthand, value, longhands[count], &parts[count]);
			if (status == 0 && parts[count] == NULL)
				status = EINVAL;
			if (status == 0) {
				roots[rooted] = &parts[count]->cell;
				status = vm_heap_add_root(realm->heap, &roots[rooted]);
				if (status == 0)
					rooted++;
			}
		}

		/* The shorthand goes and its longhands come in its place at the end. */
		if (status == 0)
			*expanded = 1;
		if (status == 0)
			status = style_list_remove_at(realm, list, (uint32_t)index);
		for (part = 0; part < count && status == 0; part++) {
			atom = vm_atom_from_ascii(realm->heap, longhands[part]);
			if (atom == NULL) {
				status = ENOMEM;
				break;
			}
			roots[rooted] = &atom->cell;
			status = vm_heap_add_root(realm->heap, &roots[rooted]);
			if (status != 0)
				break;
			status = style_list_append(realm, list, atom, parts[part], important);
			vm_heap_remove_root(realm->heap, &roots[rooted]);
		}
		while (rooted > 0) {
			rooted--;
			vm_heap_remove_root(realm->heap, &roots[rooted]);
		}

		/* A shorthand that cannot be split stays. */
		if (status == EINVAL) {
			status = 0;
			index++;
		}
	}
	return status;
}

/* Removes the declarations a grid shorthand sets (its longhands and smaller shorthands). */
static int
style_grid_remove_covered(
	struct vm_realm *realm,
	struct style_list *list,
	const struct vm_string *name,
	int *removed)
{
	struct vm_string *earlier;
	uint32_t index;
	int status;

	/* Only a shorthand covers anything. */
	if (style_shorthand_longhands(name) == NULL)
		return 0;

	/* Each covered declaration. */
	index = 0;
	while (index < list->names->length) {
		earlier = (struct vm_string *)vm_value_as_cell(list->names->elements[index]);
		if (!style_grid_covers(name, earlier)) {
			index++;
			continue;
		}
		status = style_list_remove_at(realm, list, index);
		if (status != 0)
			return status;
		*removed = 1;
	}

	/* Succeeded: none of them is left. */
	return 0;
}

/* Reads a property name argument: lower case, but a custom property's as it is. */
static int
style_property_name(
	struct vm_realm *realm,
	vm_value value,
	struct vm_string **name)
{
	struct vm_string *text;
	struct wb_units units;
	size_t index;
	int custom;
	int status;

	/* The argument's characters. */
	status = bind_to_string(realm, value, &text);
	if (status != 0)
		return status;
	wb_units_init(&units);
	status = vm_string_append_units(text, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* A custom property's name stays as it is; any other goes to lower case. */
	custom = 0;
	if (units.length >= 2U && units.data[0] == '-' && units.data[1] == '-')
		custom = 1;
	for (index = 0; !custom && index < units.length; index++) {
		if (units.data[index] >= 'A' && units.data[index] <= 'Z')
			units.data[index] = (uint16_t)(units.data[index] + 0x20U);
	}
	status = 0;
	if (!custom)
		status = style_standard_name(&units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* The name's atom. */
	*name = vm_atom_from_units(realm->heap, units.data, units.length);
	wb_units_release(&units);
	if (*name == NULL)
		return ENOMEM;

	/* Succeeded: the name. */
	return 0;
}

/* Puts the standard name in place of an alias the engine reads as another property (-webkit-transform is transform). */
static int
style_standard_name(
	struct wb_units *name)
{
	uint16_t units[STYLE_NAME_MAX];
	const char *standard;
	size_t length;

	/* A name that is no alias stays as it is. */
	standard = css_property_standard_name(name->data, name->length);
	if (standard == NULL)
		return 0;

	/* Succeeded: the standard name replaces it. */
	for (length = 0; length < STYLE_NAME_MAX && standard[length] != '\0'; length++)
		units[length] = (uint16_t)(unsigned char)standard[length];
	name->length = 0;
	return wb_units_append(name, units, length);
}

/*
 * Tells whether a name is read back as itself: a custom property's of
 * name characters after "--", or another of lower-case letters, digits and
 * hyphens (no whitespace, escape or comment the style engine would read
 * as another name).
 */
static int
style_name_settable(
	const struct vm_string *name)
{
	const unsigned char *narrow;
	const uint16_t *wide;
	uint16_t unit;
	size_t at;
	int custom;

	/* A custom property's name has something after its "--". */
	narrow = NULL;
	wide = NULL;
	if ((name->flags & VM_STRING_WIDE) != 0)
		wide = vm_string_units(name);
	else
		narrow = vm_string_latin1(name);
	custom = name->length >= 2U && (wide != NULL ? wide[0] == '-' && wide[1] == '-' : narrow[0] == '-' && narrow[1] == '-');
	if (name->length == 0 || (custom && name->length == 2U))
		return 0;

	/* Each character. */
	for (at = 0; at < name->length; at++) {
		unit = wide != NULL ? wide[at] : narrow[at];
		if ((unit >= 'a' && unit <= 'z') || (unit >= '0' && unit <= '9') || unit == '-')
			continue;
		if (custom && ((unit >= 'A' && unit <= 'Z') || unit == '_' || unit >= 0x80U))
			continue;
		return 0;
	}

	/* Succeeded: the name reads back as itself. */
	return 1;
}

/* Defines one accessor of CSSStyleDeclaration's prototype for a property, under a name. */
static int
style_accessor(
	struct bind_window *window,
	const char *name,
	struct vm_string *property)
{
	struct vm_realm *realm;
	struct vm_function *getter;
	struct vm_function *setter;
	struct vm_accessor *accessor;
	struct vm_cell *roots[4];
	unsigned registered;
	int status;

	/* The getter and the setter, which keep the property's name. */
	realm = window->realm;
	roots[0] = &property->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	roots[3] = NULL;
	registered = 0;
	while (registered < 4U) {
		status = vm_heap_add_root(realm->heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* Both functions retain the same property name for later callbacks. */
	status = js_builtin_function(realm, name, 0, style_member_get, NULL, &getter);
	if (status != 0)
		goto cleanup;
	roots[1] = &getter->object.cell;
	getter->data = vm_value_cell(property);
	vm_heap_barrier(realm->heap, &getter->object.cell, property);
	status = js_builtin_function(realm, name, 1, style_member_set, NULL, &setter);
	if (status != 0)
		goto cleanup;
	roots[2] = &setter->object.cell;
	setter->data = vm_value_cell(property);
	vm_heap_barrier(realm->heap, &setter->object.cell, property);

	/* The accessor on the prototype. */
	accessor = vm_accessor_create(realm->heap, vm_value_cell(getter), vm_value_cell(setter));
	if (accessor == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The unpublished accessor survives the prototype definition. */
	roots[3] = &accessor->cell;
	status = js_builtin_value(realm, window->prototypes[BIND_CSS_STYLE_DECLARATION], name, vm_value_cell(accessor), VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);

cleanup:
	/* The prototype owns a successfully published accessor and its functions. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Reports a failed callback or accessor publication. */
	if (status != 0)
		return status;

	/* Succeeded: the accessor is defined. */
	return 0;
}

/*
 * Writes a CSS property name in camel case: each "-" before a letter goes
 * and the letter becomes upper case; a leading "-webkit-" becomes
 * "webkit" or, with capital, "Webkit".
 */
static void
style_camel_case(
	const char *name,
	int capital,
	char out[STYLE_NAME_MAX])
{
	size_t in;
	size_t made;
	char character;

	/* A leading hyphen (of a vendor prefix) goes; the prefix's letter is upper case only with capital. */
	in = 0;
	made = 0;
	if (name[0] == '-') {
		in = 1;
		out[made] = name[in];
		if (capital && name[in] >= 'a' && name[in] <= 'z')
			out[made] = (char)(name[in] - 0x20);
		made++;
		in++;
	}

	/* Each other character, a hyphen making the next one upper case. */
	while (name[in] != '\0' && made + 1U < STYLE_NAME_MAX) {
		character = name[in];
		if (character == '-' && name[in + 1U] != '\0') {
			in++;
			character = name[in];
			if (character >= 'a' && character <= 'z')
				character = (char)(character - 0x20);
		}

		/* The character. */
		out[made] = character;
		made++;
		in++;
	}

	/* The name ends. */
	out[made] = '\0';
}

/* Tells whether a character is CSS whitespace. */
static int
style_is_space(
	uint16_t unit)
{
	/* Space, tab, line feed, form feed, carriage return. */
	switch (unit) {
	case 0x20U:
	case 0x09U:
	case 0x0aU:
	case 0x0cU:
	case 0x0dU:
		return 1;
	default:
		break;
	}

	/* Anything else. */
	return 0;
}

/* Reports the declarations as other browsers serialize them (cssText). */
static int
style_css_text_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct style_list list;
	struct vm_string *text;
	struct wb_units units;
	int computed;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A computed declaration's text is empty, as in other browsers. */
	computed = bind_computed_element(this_value, &element);
	if (computed) {
		status = bind_string(realm, "", result);
		if (status != 0)
			return status;

		/* Succeeded: the requested declaration view is available. */
		return 0;
	}

	/* The element's declarations. */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0)
		return status;

	/* Their text. */
	wb_units_init(&units);
	status = style_serialize(realm, &list, 1, &units);
	style_list_release(realm, &list);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* As a string. */
	text = vm_string_from_units(realm->heap, units.data, units.length);
	wb_units_release(&units);
	if (text == NULL)
		return ENOMEM;

	/* Succeeded: the text. */
	*result = vm_value_cell(text);
	return 0;
}

/* Replaces the declarations with the ones of a text the engine reads (cssText). */
static int
style_css_text_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct style_list given;
	struct style_list kept;
	struct vm_string *text;
	struct vm_string *written;
	struct vm_string *name;
	struct vm_string *value;
	struct vm_cell *text_root;
	struct wb_units units;
	uint32_t index;
	int clean;
	int given_live;
	int kept_live;
	int text_live;
	int important;
	int valid;
	int status;

	/* The element and the text's declarations. */
	*result = VM_VALUE_UNDEFINED;
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &text);
	if (status != 0)
		return status;
	text_root = &text->cell;
	status = vm_heap_add_root(realm->heap, &text_root);
	if (status != 0)
		return status;
	text_live = 1;
	given_live = 0;
	kept_live = 0;
	status = style_list_create(realm, &given);
	if (status != 0)
		goto cleanup;
	given_live = 1;
	wb_units_init(&units);
	status = vm_string_append_units(text, &units);
	vm_heap_remove_root(realm->heap, &text_root);
	text_live = 0;
	if (status == 0)
		status = style_parse(realm, units.data, units.length, &given, &clean);
	wb_units_release(&units);
	if (status != 0)
		goto cleanup;

	/* The ones the engine reads (the text's declarations have each property once). */
	status = style_list_create(realm, &kept);
	if (status != 0)
		goto cleanup;
	kept_live = 1;
	for (index = 0; index < given.names->length; index++) {
		name = (struct vm_string *)vm_value_as_cell(given.names->elements[index]);
		value = (struct vm_string *)vm_value_as_cell(given.values->elements[index]);
		important = vm_to_boolean(given.priorities->elements[index]);
		status = style_valid(realm, name, value, &valid);
		if (status != 0)
			goto cleanup;
		if (!valid)
			continue;
		status = style_list_append(realm, &kept, name, value, important);
		if (status != 0)
			goto cleanup;
	}

	/* Succeeded: the attribute holds them. */
	status = style_write(realm, element, &kept, &written);
	if (status == 0 && clean && element->inline_style_source == written)
		(void)style_cache_store(realm, element, &kept, vm_value_cell(written), 1);

cleanup:
	/* Each temporary list and converted input leaves the root set. */
	if (kept_live)
		style_list_release(realm, &kept);
	if (given_live)
		style_list_release(realm, &given);
	if (text_live)
		vm_heap_remove_root(realm->heap, &text_root);
	if (status != 0)
		return status;
	return 0;
}

/* Reports how many declarations there are (length). */
static int
style_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct style_list list;
	int computed;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A computed declaration lists the properties it reports. */
	computed = bind_computed_element(this_value, &element);
	if (computed) {
		*result = vm_value_int32((int32_t)bind_computed_count());
		return 0;
	}

	/* The element's declarations. */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0)
		return status;

	/* Succeeded: how many. */
	*result = vm_value_int32((int32_t)list.names->length);
	style_list_release(realm, &list);
	return 0;
}

/* Reports the name of the declaration at a place, or the empty string past the end (item). */
static int
style_item(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct style_list list;
	const char *name;
	uint32_t index;
	int computed;
	int status;

	/* A computed declaration names its properties in its order. */
	computed = bind_computed_element(this_value, &element);
	if (computed) {
		status = vm_to_uint32(realm, js_argument(args, count, 0), &index);
		if (status != 0)
			return status;
		name = bind_computed_name(index);
		if (name == NULL)
			name = "";
		status = bind_string(realm, name, result);
		return status;
	}

	/* The element's declarations and the place. */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, js_argument(args, count, 0), &index);
	if (status != 0)
		return status;
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0)
		return status;

	/* A place past the end has no name. */
	if (index >= list.names->length) {
		status = bind_string(realm, "", result);
		style_list_release(realm, &list);
		return status;
	}

	/* Succeeded: the name. */
	*result = list.names->elements[index];
	style_list_release(realm, &list);
	return 0;
}

/* Reports a property's value, or the empty string (getPropertyValue). */
static int
style_get_property_value(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct style_list list;
	struct vm_string *name;
	struct vm_string *value;
	struct vm_cell *name_root;
	uint32_t index;
	int present;
	int computed;
	int status;

	/* A computed declaration's value is the element's resolved one. */
	computed = bind_computed_element(this_value, &element);
	if (computed) {
		status = style_property_name(realm, js_argument(args, count, 0), &name);
		if (status != 0)
			return status;
		name_root = &name->cell;
		status = vm_heap_add_root(realm->heap, &name_root);
		if (status != 0)
			return status;
		status = bind_computed_value(realm, element, name, result);
		vm_heap_remove_root(realm->heap, &name_root);
		if (status != 0)
			return status;

		/* Succeeded: the requested declaration view is available. */
		return 0;
	}

	/* The element, the name and the declarations. */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	status = style_property_name(realm, js_argument(args, count, 0), &name);
	if (status != 0)
		return status;
	name_root = &name->cell;
	status = vm_heap_add_root(realm->heap, &name_root);
	if (status != 0)
		return status;
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &name_root);
		return status;
	}

	/* A property not there is the empty string. */
	present = style_find(&list, name, &index);
	if (!present) {
		status = style_decoration_get(realm, &list, name, result, &present);
		if (status == 0 && !present)
			status = style_grid_get(realm, &list, name, result, &present);
		if (status == 0 && !present)
			status = style_box_get(realm, &list, name, result, &present);
		if (status != 0) {
			style_list_release(realm, &list);
			vm_heap_remove_root(realm->heap, &name_root);
			return status;
		}

		/* A synthesized shorthand already supplied the public value. */
		if (present) {
			style_list_release(realm, &list);
			vm_heap_remove_root(realm->heap, &name_root);
			return 0;
		}
	}

	/* Name classification is complete before an absent-value result is allocated. */
	vm_heap_remove_root(realm->heap, &name_root);
	/* An absent declaration yields the ordinary empty string. */
	if (!present) {
		status = bind_string(realm, "", result);
		style_list_release(realm, &list);
		if (status != 0)
			return status;

		/* Succeeded: the requested declaration view is available. */
		return 0;
	}

	/* A canonical number view does not round the declaration used by later layout or CSSOM writes. */
	value = (struct vm_string *)vm_value_as_cell(list.values->elements[index]);
	status = style_canonical_factor(realm, name, value, &value);
	if (status != 0) {
		style_list_release(realm, &list);
		return status;
	}

	/* Publish the selected string before releasing its transient declaration list. */
	*result = vm_value_cell(value);
	style_list_release(realm, &list);

	/* Succeeded: the native declaration's public value is available. */
	return 0;
}

/* Reports "important" for a property declared !important, or the empty string (getPropertyPriority). */
static int
style_get_property_priority(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct style_list list;
	struct vm_string *name;
	struct vm_cell *name_root;
	uint32_t index;
	int present;
	int important;
	int computed;
	int status;

	/* A computed declaration has no priorities. */
	computed = bind_computed_element(this_value, &element);
	if (computed) {
		status = bind_string(realm, "", result);
		return status;
	}

	/* The element, the name and the declarations. */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	status = style_property_name(realm, js_argument(args, count, 0), &name);
	if (status != 0)
		return status;
	name_root = &name->cell;
	status = vm_heap_add_root(realm->heap, &name_root);
	if (status != 0)
		return status;
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &name_root);
		return status;
	}

	/* Whether the property is there and important. */
	important = 0;
	present = style_find(&list, name, &index);
	vm_heap_remove_root(realm->heap, &name_root);
	if (present)
		important = vm_to_boolean(list.priorities->elements[index]);

	/* The priority's word. */
	if (important) {
		status = bind_string(realm, "important", result);
	} else {
		status = bind_string(realm, "", result);
	}

	/* Temporary declarations are no longer needed after the word is allocated. */
	style_list_release(realm, &list);

	/* A string that could not be made. */
	if (status != 0)
		return status;

	/* Succeeded: the word. */
	return 0;
}

/*
 * Sets a property to a value with an optional "important" priority; an
 * empty value removes it (setProperty).
 */
static int
style_set_property(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *name;
	struct vm_string *value;
	struct vm_string *priority;
	struct vm_cell *roots[3];
	vm_value old_value;
	unsigned registered;
	int important;
	int status;

	/* The element, the name, the value and the priority. */
	*result = VM_VALUE_UNDEFINED;
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	roots[0] = NULL;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	while (registered < 3U) {
		status = vm_heap_add_root(realm->heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* Converts each argument while retaining earlier converted strings. */
	status = style_property_name(realm, js_argument(args, count, 0), &name);
	if (status != 0)
		goto cleanup;
	roots[0] = &name->cell;
	status = bind_to_string(realm, js_argument(args, count, 1), &value);
	if (status != 0)
		goto cleanup;
	roots[1] = &value->cell;
	priority = NULL;
	if (count > 2U && args[2] != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, args[2], &priority);
		if (status != 0)
			goto cleanup;
		roots[2] = &priority->cell;
	}

	/* An empty value removes the property. */
	if (value->length == 0) {
		status = style_remove(realm, element, name, &old_value);
		goto cleanup;
	}

	/* The name must be a property's as it is, or a custom property's of name characters. */
	if (!style_name_settable(name))
		goto cleanup;

	/* The priority must be "important" or nothing. */
	important = 0;
	if (priority != NULL && priority->length != 0) {
		important = vm_string_equal_ascii(priority, "important");
		if (!important)
			goto cleanup;
	}

	/* Succeeded: the property is set. */
	status = style_set(realm, element, name, value, important);

cleanup:
	/* Converted arguments leave the root set after the mutation returns. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Reports a failed conversion or mutation. */
	if (status != 0)
		return status;
	return 0;
}

/* Removes a property and reports the value it had (removeProperty). */
static int
style_remove_property(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_string *name;
	int status;

	/* The element and the name. */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	status = style_property_name(realm, js_argument(args, count, 0), &name);
	if (status != 0)
		return status;

	/* Succeeded: the property is gone. */
	status = style_remove(realm, element, name, result);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Reads the name at an index of an element's declaration as item does, and
 * how many there are, without the caller's realm: the arrays are temporary,
 * so the element's window's realm, or the running script's, serves.  The
 * name is VM_VALUE_EMPTY past the end, and both are empty without a realm.
 */
static int
style_native_name(
	const struct vm_object *declaration,
	uint32_t index,
	vm_value *name,
	uint32_t *length)
{
	struct bind_window *window;
	struct vm_realm *realm;
	struct style_list list;
	struct dom_node *node;
	int status;

	/* The element and a realm of its heap. */
	*name = VM_VALUE_EMPTY;
	*length = 0;
	node = bind_node_of(declaration->internal);
	if (node == NULL || node->type != DOM_ELEMENT || node->document == NULL)
		return 0;
	window = node->document->view;
	if (window != NULL) {
		realm = window->realm;
	} else {
		realm = vm_incumbent_realm(node->document->heap);
		if (realm == NULL)
			return 0;
	}

	/* Succeeded: the declarations item reads. */
	status = style_read(realm, (struct dom_element *)node, &list, 0, NULL, NULL);
	if (status != 0)
		return status;
	*length = list.names->length;
	if (index < *length)
		*name = list.names->elements[index];
	style_list_release(realm, &list);
	return 0;
}

/* Supplies the read-only entry of an index that has a declaration, and leaves every other key to ordinary storage. */
static int
style_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	uint32_t length;
	uint32_t index;
	vm_value name;
	int is_index;
	int status;

	/* Only an index of a declaration is the declaration's. */
	is_index = bind_legacy_index_key(key, &index);
	if (!is_index)
		return 0;
	status = style_native_name(object, index, &name, &length);
	if (status != 0)
		return -status;
	if (name == VM_VALUE_EMPTY)
		return 0;

	/* Succeeded: the name, as an entry that is not writable. */
	property->temporary = name;
	property->holder = object;
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE;
	return 1;
}

/* Lists the indices of the declarations before the ordinary keys. */
static int
style_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	uint32_t length;
	uint32_t index;
	vm_value key;
	int status;

	UNUSED_PARAMETER(heap);

	/* How many declarations there are. */
	status = style_native_name(object, UINT32_MAX, &key, &length);
	if (status != 0)
		return status;
	if (length > (uint32_t)INT32_MAX)
		length = (uint32_t)INT32_MAX;

	/* Each index as the key a script's access gives it. */
	for (index = 0; index < length; index++) {
		key = vm_value_int32((int32_t)index);
		status = wb_vector_push(keys, &key);
		if (status != 0)
			return status;
	}

	/* Succeeded: the keys. */
	return 0;
}

/* Refuses to define an index, which has no setter, and leaves every other key ordinary. */
static int
style_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	uint32_t index;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(object);
	UNUSED_PARAMETER(descriptor);

	/* An index is refused. */
	*handled = bind_legacy_index_key(key, &index);
	*done = 0;
	return 0;
}

/* Keeps the indices of declarations, and removes nothing at the other indices. */
static int
style_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	uint32_t length;
	uint32_t index;
	vm_value name;
	int is_index;
	int status;

	UNUSED_PARAMETER(heap);

	/* Every other key is deleted as an ordinary property. */
	*handled = 0;
	*deleted = 1;
	is_index = bind_legacy_index_key(key, &index);
	if (!is_index)
		return 0;

	/* An index with a declaration stays; one without succeeds. */
	*handled = 1;
	status = style_native_name(object, index, &name, &length);
	if (status != 0)
		return status;
	if (name != VM_VALUE_EMPTY)
		*deleted = 0;
	return 0;
}

/* Refuses to seal a declaration, whose indices follow its style attribute. */
static int
style_prevent_extensions(
	struct vm_object *object,
	int *allowed)
{
	UNUSED_PARAMETER(object);

	/* Refused before any state changes. */
	*allowed = 0;
	return 0;
}

/* Reports the value of the property an accessor stands for, or the empty string. */
static int
style_member_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct style_list list;
	struct vm_function *callee;
	struct vm_string *name;
	struct vm_string *value;
	uint32_t index;
	int present;
	int computed;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The property; a computed declaration's value is the element's resolved one. */
	callee = js_builtin_callee(realm);
	name = (struct vm_string *)vm_value_as_cell(callee->data);
	computed = bind_computed_element(this_value, &element);
	if (computed) {
		status = bind_computed_value(realm, element, name, result);
		if (status != 0)
			return status;

		/* Succeeded: the requested declaration view is available. */
		return 0;
	}

	/* The element and the declarations. */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0)
		return status;

	/* A property not there is the empty string. */
	present = style_find(&list, name, &index);
	if (!present) {
		status = style_decoration_get(realm, &list, name, result, &present);
		if (status == 0 && !present)
			status = style_grid_get(realm, &list, name, result, &present);
		if (status != 0) {
			style_list_release(realm, &list);
			return status;
		}

		/* A synthesized shorthand already supplied the public value. */
		if (present) {
			style_list_release(realm, &list);
			return 0;
		}
	}

	/* An absent declaration yields the ordinary empty string. */
	if (!present) {
		status = bind_string(realm, "", result);
		style_list_release(realm, &list);
		if (status != 0)
			return status;

		/* Succeeded: the requested declaration view is available. */
		return 0;
	}

	/* A canonical number view does not round the declaration used by later layout or CSSOM writes. */
	value = (struct vm_string *)vm_value_as_cell(list.values->elements[index]);
	status = style_canonical_factor(realm, name, value, &value);
	if (status != 0) {
		style_list_release(realm, &list);
		return status;
	}

	/* Publish the selected string before releasing its transient declaration list. */
	*result = vm_value_cell(value);
	style_list_release(realm, &list);

	/* Succeeded: the native declaration's public value is available. */
	return 0;
}

/* Sets the property an accessor stands for; an empty value removes it. */
static int
style_member_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vm_function *callee;
	struct vm_string *name;
	struct vm_string *value;
	vm_value old_value;
	vm_value given;
	int status;

	/* The element and the property. */
	*result = VM_VALUE_UNDEFINED;
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	callee = js_builtin_callee(realm);
	name = (struct vm_string *)vm_value_as_cell(callee->data);

	/* Null removes the property, as the empty string does. */
	given = js_argument(args, count, 0);
	if (given == VM_VALUE_NULL) {
		status = style_remove(realm, element, name, &old_value);
		return status;
	}

	/* The value. */
	status = bind_to_string(realm, given, &value);
	if (status != 0)
		return status;

	/* An empty value removes the property. */
	if (value->length == 0) {
		status = style_remove(realm, element, name, &old_value);
		return status;
	}

	/* Succeeded: the property is set, without a priority. */
	status = style_set(realm, element, name, value, 0);
	if (status != 0)
		return status;
	return 0;
}
