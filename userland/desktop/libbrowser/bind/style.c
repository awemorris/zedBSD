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
 * canonical form.  A shorthand that has longhands of its own (margin,
 * border, outline, overflow and the like) is split into them when it is
 * read, and the longhands are put together again as the shorthand when
 * they are written; any other shorthand is kept as it is written.  A new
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
#define STYLE_MEMO_ENTRIES	256U
#define STYLE_MEMO_UNITS	46U

/* How many characters the text of declarations is first given room for. */
#define STYLE_WRITE_ROOM	512U

/* How many declarations a serialization marks without allocating. */
#define STYLE_CONSUMED_ROOM	64U

/* How many declarations an element keeps the parts of its written text for (more are written whole each time). */
#define STYLE_STARTS_ROOM	64U

/* The families of shorthands: those whose longhands start alike (a name in none is no longhand of a shorthand). */
enum style_family {
	STYLE_FAMILY_NONE,
	STYLE_FAMILY_BORDER,
	STYLE_FAMILY_MARGIN,
	STYLE_FAMILY_PADDING,
	STYLE_FAMILY_INSET,
	STYLE_FAMILY_OUTLINE,
	STYLE_FAMILY_OVERFLOW,
	STYLE_FAMILY_GAP
};

/*
 * Where each declaration's part of a written text starts, and where the
 * text ends (at[count]).  The part of the longhands a shorthand puts
 * together is at the first of them and the others' parts are empty; a part
 * after another starts with the space between them.  kept is 0 when the
 * declarations were too many to keep the places of.
 */
struct style_starts {
	uint32_t at[STYLE_STARTS_ROOM + 1U];
	int kept;
};

/*
 * The text an element's declarations were last written as, with the places
 * of their parts (an array of the numbers style_starts holds), and a
 * declaration whose value or priority has changed since (changed); any
 * other that has changed is of its family.
 */
struct style_previous {
	const struct vm_string *text;
	const struct vm_object *starts;
	uint32_t changed;
};

struct style_memo_entry {
	uint16_t length;
	uint8_t valid;
	uint16_t units[STYLE_MEMO_UNITS];
};

/*
 * What a window remembers of how the values of a shorthand's longhands put
 * together: a direct-mapped table keyed by the shorthand and the characters
 * of the values (a longer key is not remembered).  The answer depends on
 * them alone, never on where the strings are.
 */
#define STYLE_JOIN_ENTRIES	128U
#define STYLE_JOIN_KEY_UNITS	128U
#define STYLE_JOIN_TEXT_UNITS	64U

struct style_join_entry {
	uint16_t key_length;
	uint16_t text_length;
	uint8_t row;
	uint8_t result;
	uint8_t omitted;
	uint16_t key[STYLE_JOIN_KEY_UNITS];
	uint16_t text[STYLE_JOIN_TEXT_UNITS];
};

struct style_memo {
	struct style_memo_entry entries[STYLE_MEMO_ENTRIES];
	struct style_join_entry joins[STYLE_JOIN_ENTRIES];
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
static int style_cache_store(struct vm_realm *realm, struct dom_element *element, const struct style_list *list, vm_value key, int exact, const struct style_starts *starts);
static int style_round_trips(const struct vm_string *text, int name);
static int style_value_close(struct vm_realm *realm, struct vm_string *value, struct vm_string **out);
static int style_parse_one(struct vm_realm *realm, const uint16_t *units, size_t start, size_t end, int open, struct style_list *list);
static int style_line_break(const uint16_t *units, size_t start, size_t end);
static int style_value_suspect(const uint16_t *units, size_t start, size_t end);
static int style_name_decode(const uint16_t *units, size_t start, size_t end, struct wb_units *out, int *ok);
static void style_trim(const uint16_t *units, size_t *start, size_t *end);
static int style_strip_important(const uint16_t *units, size_t start, size_t *end);
static int style_write(struct vm_realm *realm, struct dom_element *element, const struct style_list *list, const struct style_previous *previous, struct style_starts *starts, struct vm_string **written, int *readback);
static int style_serialize(struct vm_realm *realm, const struct style_list *list, int canonical, struct wb_units *units, int *lossy, const struct style_previous *previous, struct style_starts *starts);
static int style_append_previous(struct wb_units *units, const struct style_previous *previous, uint32_t first, uint32_t last, uint32_t *starts);
static uint8_t style_name_family(const struct vm_string *name);
static int style_serialize_at(struct vm_realm *realm, const struct style_list *list, uint32_t index, uint8_t *consumed, const uint8_t *families, struct wb_units *units, int *grouped, int *lossy);
static int style_find(const struct style_list *list, const struct vm_string *name, uint32_t *index);
static int style_set(struct vm_realm *realm, struct dom_element *element, struct vm_string *name, struct vm_string *value, int important);
static int style_remove(struct vm_realm *realm, struct dom_element *element, struct vm_string *name, vm_value *old_value);
static int style_list_create(struct vm_realm *realm, struct style_list *list);
static void style_list_release(struct vm_realm *realm, struct style_list *list);
static int style_list_append(struct vm_realm *realm, struct style_list *list, struct vm_string *name, struct vm_string *value, int important);
static int style_list_remove_at(struct vm_realm *realm, struct style_list *list, uint32_t index);
static int style_list_collapse(struct vm_realm *realm, struct style_list *list);
static int style_valid(struct vm_realm *realm, const struct vm_string *name, const struct vm_string *value, int *valid);
static int style_valid_text(struct vm_realm *realm, const uint16_t *text, size_t length, int *valid);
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
struct style_expansion;
static const struct style_expansion *style_expansion_of(const struct vm_string *name);
static int style_expansion_member(const struct style_expansion *expansion, const struct vm_string *name);
static int style_expansion_get(struct vm_realm *realm, const struct style_list *list, const struct vm_string *name, vm_value *result, int *present);
static int style_expansion_important(const struct style_list *list, const struct vm_string *name);
static int style_list_append_declaration(struct vm_realm *realm, struct style_list *list, struct vm_string *name, struct vm_string *value, int important);
static int style_remove_covered(struct vm_realm *realm, struct style_list *list, const struct style_expansion *expansion, int longhands, int keep_own, int *removed);
static int style_set_shorthand(struct vm_realm *realm, struct style_list *list, const struct style_expansion *expansion, int important, const struct vm_string *value, int *whole, int *changed, uint32_t *place);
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
		status = style_cache_store(realm, element, list, from, clean, NULL);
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
 * The slots of the element's array are the source, the three arrays,
 * whether the declarations are exact, the places of the declarations' parts
 * of the text they were written as (starts, when given) and that text (the
 * source, or nothing when the places are not kept).  The strings are kept
 * as cells, so they cannot be taken for others of the same address.
 */
static int
style_cache_store(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct style_list *list,
	vm_value key,
	int exact,
	const struct style_starts *starts)
{
	struct vm_object *cache;
	struct vm_object *places;
	struct vm_cell *root;
	uint32_t count;
	uint32_t at;
	int32_t index;
	int present;
	int keep;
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
		for (index = 0; index < 7 && status == 0; index++)
			status = vm_object_define(realm->heap, cache, vm_value_int32(index), VM_VALUE_UNDEFINED, VM_PROPERTY_DEFAULT);
		vm_heap_remove_root(realm->heap, &root);
		if (status != 0)
			return status;
		element->inline_style_cache = cache;
		dom_node_barrier(&element->node, cache);
	}

	/* Forgets the places kept for an earlier text; they are kept again below when this one has them. */
	cache->elements[6] = VM_VALUE_UNDEFINED;
	places = NULL;
	keep = 0;
	if (starts != NULL && starts->kept) {
		keep = vm_value_is_cell(key);
	}

	/* Finds or makes the array that holds the places of the parts (it stays with the element from one writing to the next). */
	status = 0;
	count = list->names->length + 1U;
	if (keep) {
		present = vm_value_is_object(cache->elements[5]);
		if (present) {
			places = (struct vm_object *)vm_value_as_cell(cache->elements[5]);
		} else {
			status = bind_array_create(realm, &places);
			if (status == 0) {
				cache->elements[5] = vm_value_cell(places);
				vm_heap_barrier(realm->heap, &cache->cell, places);
			}
		}
	}

	/* Gives the array a number for every place (the numbers are set below, after the last allocation). */
	while (keep && status == 0 && places->length < count) {
		status = vm_object_define(realm->heap, places, vm_value_int32((int32_t)places->length), vm_value_int32(0), VM_PROPERTY_DEFAULT);
	}

	/* Keeps no places when they could not be made (the declarations are kept all the same). */
	if (status != 0)
		places = NULL;

	/* Stores the places of the parts. */
	for (at = 0; places != NULL && at < count; at++)
		places->elements[at] = vm_value_int32((int32_t)starts->at[at]);

	/* Succeeded: the declarations and the source they stand for (stored with no allocation before the barrier). */
	cache->elements[1] = vm_value_cell(list->names);
	cache->elements[2] = vm_value_cell(list->values);
	cache->elements[3] = vm_value_cell(list->priorities);
	cache->elements[4] = vm_value_boolean(exact);
	if (places != NULL)
		cache->elements[6] = key;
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
		status = style_list_append_declaration(realm, list, name, value, important);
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

/*
 * Writes declarations to an element's style attribute as other browsers
 * serialize them.  *readback is 1 when reading the attribute again gives
 * the declarations as they are.  The text they were last written as
 * (previous, when given) gives the parts that have not changed, and starts
 * is given the places of the parts of the new text.
 */
static int
style_write(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct style_list *list,
	const struct style_previous *previous,
	struct style_starts *starts,
	struct vm_string **written,
	int *readback)
{
	struct vm_string *source;
	struct vm_string *text;
	struct vm_cell *roots[2];
	struct wb_units raw;
	struct wb_units visible;
	unsigned index;
	unsigned registered;
	int factors;
	int lossy;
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
	status = wb_units_reserve(&raw, STYLE_WRITE_ROOM);
	if (status != 0)
		goto cleanup;
	status = style_serialize(realm, list, 0, &raw, &lossy, previous, starts);
	if (status != 0)
		goto cleanup;
	*readback = !lossy;
	factors = 0;
	for (index = 0; index < list->names->length; index++)
		factors |= style_factor_name((const struct vm_string *)vm_value_as_cell(list->names->elements[index]));
	if (factors) {
		status = style_serialize(realm, list, 1, &visible, NULL, NULL, NULL);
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

/*
 * Writes declarations as "name: value;" (with " !important" when they are),
 * separated by spaces.  Longhands that make a shorthand are written as it,
 * in the place of the first of them; *lossy (when given) is set to 1 when
 * what is written does not read back as the declarations were.  Given the
 * text the declarations were last written as (previous, which read back as
 * they were), the parts of the declarations that cannot have changed are
 * taken from it: a value is written by itself or with the longhands of its
 * family alone, so only the changed declaration and the others of its
 * family are written again.  starts (when given) is given where the parts
 * start.
 */
static int
style_serialize(
	struct vm_realm *realm,
	const struct style_list *list,
	int canonical,
	struct wb_units *units,
	int *lossy,
	const struct style_previous *previous,
	struct style_starts *starts)
{
	static const uint16_t colon[] = {':', ' '};
	static const uint16_t important[] = {' ', '!', 'i', 'm', 'p', 'o', 'r', 't', 'a', 'n', 't'};
	static const uint16_t semicolon = ';';
	static const uint16_t space = ' ';
	uint8_t room[STYLE_CONSUMED_ROOM * 2U];
	const struct vm_string *name;
	struct vm_string *value;
	uint8_t *consumed;
	uint8_t *families;
	uint8_t *spare;
	uint32_t index;
	uint32_t count;
	uint32_t last;
	uint32_t *places;
	uint8_t family;
	int copy;
	int ignored;
	int grouped;
	int priority;
	int usable;
	int keep;
	int status;

	/* Decides whether the places of the parts are kept, which they are for a list that is not long. */
	count = list->names->length;
	keep = 0;
	if (starts != NULL && count <= STYLE_STARTS_ROOM)
		keep = 1;
	if (starts != NULL)
		starts->kept = keep;

	/* Drops the earlier text unless its places were kept for as many declarations as there are now. */
	if (previous != NULL) {
		usable = 1;
		if (previous->changed >= count)
			usable = 0;
		else if (previous->starts->length <= count)
			usable = 0;
		else if (!vm_value_is_int32(previous->starts->elements[count]))
			usable = 0;
		else if ((uint32_t)vm_value_as_int32(previous->starts->elements[count]) != previous->text->length)
			usable = 0;
		if (!usable)
			previous = NULL;
	}

	/* The declarations a shorthand has put together are not written again, and the names that may be a shorthand's longhands are known (a long list needs room of its own). */
	if (lossy == NULL)
		lossy = &ignored;
	*lossy = 0;
	spare = NULL;
	consumed = room;
	if (list->names->length > STYLE_CONSUMED_ROOM) {
		spare = (uint8_t *)malloc((size_t)list->names->length * 2U);
		if (spare == NULL)
			return ENOMEM;
		consumed = spare;
	}
	families = consumed + list->names->length;
	memset(consumed, 0, list->names->length);
	for (index = 0; index < list->names->length; index++)
		families[index] = style_name_family((const struct vm_string *)vm_value_as_cell(list->names->elements[index]));

	/* Writes each declaration, taking the ones that cannot have changed from the earlier text. */
	family = STYLE_FAMILY_NONE;
	if (previous != NULL)
		family = families[previous->changed];
	status = 0;
	for (index = 0; index < list->names->length && status == 0; index++) {
		/* Notes where this declaration's part starts. */
		if (keep)
			starts->at[index] = (uint32_t)units->length;
		if (consumed[index])
			continue;

		/* Copies the declarations that are not of the changed one's family as they were written before. */
		copy = 0;
		if (previous != NULL && index != previous->changed) {
			if (family == STYLE_FAMILY_NONE)
				copy = 1;
			else if (families[index] != family)
				copy = 1;
		}
		if (copy) {
			last = index + 1U;
			while (last < count && last != previous->changed) {
				if (family != STYLE_FAMILY_NONE && families[last] == family)
					break;
				last++;
			}
			places = NULL;
			if (keep)
				places = starts->at;
			status = style_append_previous(units, previous, index, last, places);
			index = last - 1U;
			continue;
		}
		name = (const struct vm_string *)vm_value_as_cell(list->names->elements[index]);
		value = (struct vm_string *)vm_value_as_cell(list->values->elements[index]);
		priority = vm_to_boolean(list->priorities->elements[index]);

		/* Longhands of a shorthand are written together. */
		status = style_serialize_at(realm, list, index, consumed, families, units, &grouped, lossy);
		if (status != 0 || grouped)
			continue;

		/* A public view canonicalizes a component without rewriting the underlying declaration value. */
		if (canonical) {
			status = style_canonical_factor(realm, name, value, &value);
			if (status != 0)
				break;
		}

		/* A space before every declaration but the first. */
		if (units->length != 0)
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

	/* Notes where the text ends, which is where the part of the last declaration ends. */
	if (keep)
		starts->at[count] = (uint32_t)units->length;
	free(spare);

	/* A failure to grow the text. */
	if (status != 0)
		return status;

	/* Succeeded: the text. */
	return 0;
}

/*
 * Appends the parts of declarations (first to before last) in the text
 * declarations were last written as, after a space unless they are the
 * first of the new text, and tells where the parts of the declarations
 * after the first start in it (starts, when given).
 */
static int
style_append_previous(
	struct wb_units *units,
	const struct style_previous *previous,
	uint32_t first,
	uint32_t last,
	uint32_t *starts)
{
	static const uint16_t space = ' ';
	const unsigned char *narrow;
	const uint16_t *wide;
	uint32_t start;
	uint32_t end;
	uint32_t place;
	uint32_t at;
	uint16_t unit;
	size_t mark;
	size_t base;
	int status;

	/* Finds the parts in the earlier text. */
	start = (uint32_t)vm_value_as_int32(previous->starts->elements[first]);
	end = (uint32_t)vm_value_as_int32(previous->starts->elements[last]);
	if (end > previous->text->length)
		return EINVAL;
	if (start > end)
		return EINVAL;

	/* Reads the earlier text as it is stored. */
	wide = NULL;
	narrow = NULL;
	if ((previous->text->flags & VM_STRING_WIDE) != 0)
		wide = vm_string_units(previous->text);
	else
		narrow = vm_string_latin1(previous->text);

	/* Leaves out the space that came before the parts. */
	if (start < end) {
		if (wide != NULL)
			unit = wide[start];
		else
			unit = narrow[start];
		if (unit == ' ')
			start++;
	}

	/* Puts a space before the parts, unless they are the first or say nothing. */
	mark = units->length;
	if (start != end && mark != 0) {
		status = wb_units_append(units, &space, 1);
		if (status != 0)
			return status;
	}
	base = units->length;

	/* Copies their characters. */
	if (wide != NULL) {
		status = wb_units_append(units, wide + start, end - start);
		if (status != 0)
			return status;
	} else {
		status = wb_units_reserve(units, end - start);
		if (status != 0)
			return status;

		for (at = start; at < end; at++)
			units->data[units->length++] = narrow[at];
	}

	/* Tells where the later parts start (an empty part before the first that says something is at the space). */
	if (starts != NULL) {
		for (at = first + 1U; at < last; at++) {
			place = (uint32_t)vm_value_as_int32(previous->starts->elements[at]);
			if (place <= start)
				starts[at] = (uint32_t)mark;
			else
				starts[at] = (uint32_t)(base + (place - start));
		}
	}

	/* Succeeded: the parts are in the new text. */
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
	struct style_previous previous;
	const struct style_previous *earlier;
	struct style_starts starts;
	const struct style_expansion *expansion;
	const struct vm_string *kept_text;
	const struct vm_object *kept_starts;
	struct vm_object *cache;
	struct vm_string *written;
	struct vm_cell *roots[2];
	uint32_t index;
	uint32_t later;
	uint32_t length;
	uint32_t place;
	unsigned registered;
	vm_value key;
	int expanded;
	int present;
	int read_exact;
	int exact;
	int untouched;
	int kept;
	int valid;
	int whole;
	int changed;
	int readback;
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

	/*
	 * Finds the text these very declarations were last written as, which
	 * the element keeps with the places of their parts when it can.
	 */
	previous.text = NULL;
	kept_text = NULL;
	kept_starts = NULL;
	cache = element->inline_style_cache;
	kept = 0;
	if (key != VM_VALUE_NULL && cache != NULL) {
		if (cache->elements[6] != key)
			kept = 0;
		else if (cache->elements[1] != vm_value_cell(list.names))
			kept = 0;
		else
			kept = vm_value_is_object(cache->elements[5]);
	}
	if (kept) {
		kept_text = (const struct vm_string *)vm_value_as_cell(key);
		kept_starts = (const struct vm_object *)vm_value_as_cell(cache->elements[5]);
	}

	/* Tells whether the declaration set is the only thing that changes (the other changes are written whole). */
	untouched = 1;
	if (vm_string_equal_ascii(name, "text-decoration")) {
		/* A later shorthand replaces all four earlier longhand values, so more than this declaration changes. */
		untouched = 0;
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
		untouched = 0;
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
	if (expanded || present) {
		length = UINT32_MAX;
		untouched = 0;
	}

	/* A shorthand takes the place of its longhands, or of the declarations it covers when its value stays whole. */
	expansion = style_expansion_of(name);
	if (expansion != NULL) {
		status = style_set_shorthand(realm, &list, expansion, important, value, &whole, &changed, &place);
		if (status != 0)
			goto cleanup;

		/* Declarations that went or were appended move the parts of the others. */
		if (changed && place == UINT32_MAX)
			untouched = 0;
		if (!whole) {
			/* Longhands in place of the value change nothing when they already have it. */
			if (!changed) {
				if (key != VM_VALUE_NULL)
					(void)style_cache_store(realm, element, &list, key, read_exact, NULL);
				goto cleanup;
			}

			/* Only longhands of the shorthand have taken values in place, and they are all of one family. */
			if (untouched && kept_text != NULL) {
				previous.text = kept_text;
				previous.starts = kept_starts;
				previous.changed = place;
			}
			goto write;
		}
		if (changed)
			length = UINT32_MAX;
	}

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
				(void)style_cache_store(realm, element, &list, key, read_exact, NULL);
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
			untouched = 0;
			status = style_list_remove_at(realm, &list, later);
			if (status != 0)
				goto cleanup;
		}

		/* Nothing but this declaration has changed since the declarations were last written. */
		if (untouched && kept_text != NULL) {
			previous.text = kept_text;
			previous.starts = kept_starts;
			previous.changed = index;
		}
	}

write:
	/* Succeeded: the attribute holds the declarations, which the element keeps unless another change came in between. */
	earlier = NULL;
	if (previous.text != NULL)
		earlier = &previous;
	status = style_write(realm, element, &list, earlier, &starts, &written, &readback);
	if (status == 0 && exact && readback && element->inline_style_source == written)
		(void)style_cache_store(realm, element, &list, vm_value_cell(written), 1, &starts);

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
	struct style_starts starts;
	const struct style_expansion *expansion;
	struct vm_cell *old_root;
	struct vm_string *value;
	struct vm_cell *name_root;
	struct vm_string *written;
	uint32_t index;
	vm_value key;
	vm_value joined;
	int present;
	int removed;
	int expanded;
	int exact;
	int decoration;
	int old_registered;
	int readback;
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

	/* A shorthand goes with its longhands, and reports the value they make together. */
	expansion = style_expansion_of(name);
	if (expansion != NULL) {
		status = style_expansion_get(realm, &list, name, &joined, &present);
		if (status != 0)
			goto cleanup;
		if (present) {
			*old_value = joined;
			old_root = vm_value_as_cell(joined);
		}
		status = style_remove_covered(realm, &list, expansion, 1, 1, &removed);
		if (status != 0)
			goto cleanup;
	}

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
			(void)style_cache_store(realm, element, &list, key, exact, NULL);
		goto cleanup;
	}

	/* Succeeded: the attribute holds the rest, which the element keeps unless another change came in between. */
	status = style_write(realm, element, &list, NULL, &starts, &written, &readback);
	if (status == 0 && exact && readback && !expanded && element->inline_style_source == written)
		(void)style_cache_store(realm, element, &list, vm_value_cell(written), 1, &starts);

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
	struct wb_units text;
	int status;

	/* The declaration's text. */
	wb_units_init(&text);
	status = vm_string_append_units(name, &text);
	if (status == 0)
		status = wb_units_append(&text, &colon, 1);
	if (status == 0)
		status = vm_string_append_units(value, &text);
	if (status == 0)
		status = style_valid_text(realm, text.data, text.length, valid);
	wb_units_release(&text);
	if (status != 0)
		return status;

	/* Succeeded: the answer is in *valid. */
	return 0;
}

/* Tells whether the style engine reads a declaration, given as text. */
static int
style_valid_text(
	struct vm_realm *realm,
	const uint16_t *text,
	size_t length,
	int *valid)
{
	struct bind_window *window;
	struct style_memo_entry *entry;
	uint32_t hash;
	size_t at;
	int status;

	/* The answer the window's memo has for this declaration, or the engine's. */
	window = bind_window_of(realm);
	entry = NULL;
	if (window != NULL && length <= STYLE_MEMO_UNITS) {
		if (window->style_memo == NULL)
			window->style_memo = calloc(1, sizeof(*window->style_memo));
		if (window->style_memo != NULL) {
			hash = 2166136261U;
			for (at = 0; at < length; at++)
				hash = (hash ^ text[at]) * 16777619U;
			entry = &window->style_memo->entries[hash & (STYLE_MEMO_ENTRIES - 1U)];
			if (entry->length == length && entry->length != 0 &&
			    memcmp(entry->units, text, length * sizeof(uint16_t)) == 0) {
				*valid = entry->valid;
				return 0;
			}
		}
	}
	status = css_declaration_valid(realm->heap, text, length, valid);
	if (status == 0 && entry != NULL) {
		entry->length = (uint16_t)length;
		entry->valid = (uint8_t)(*valid != 0);
		memcpy(entry->units, text, length * sizeof(uint16_t));
	}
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
	uint16_t first;
	int same;

	/* Refuses at once a name that cannot be one: they are 9 or 11 characters long and start with an 'f'. */
	if (name->length != 9U && name->length != 11U)
		return 0;
	first = vm_string_at(name, 0);
	if (first != 'f')
		return 0;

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

/*
 * The shorthands whose longhands are split out of them when a declaration
 * is read and put together again when declarations are written (the order
 * is the longest first, as a set of longhands is tried against it).
 */
#define STYLE_SPLIT_MAX		12U

/* How many top-level components a shorthand's value is read with. */
#define STYLE_PARTS_MAX		4U

/* How a shorthand's value is shared among its longhands. */
enum style_kind {
	STYLE_KIND_EDGES,	/* the width, style and color of several sides, in that order */
	STYLE_KIND_FOUR,	/* top, right, bottom, left */
	STYLE_KIND_OUTLINE,	/* color, style, width */
	STYLE_KIND_EDGE,	/* the width, style and color of one side */
	STYLE_KIND_TWO		/* start and end (or x and y, or row and column) */
};

/* A longhand's name and its length (to tell names apart without reading them). */
struct style_longhand {
	const char *name;
	uint8_t length;
};

#define STYLE_LONGHAND(text)	{ text, (uint8_t)(sizeof(text) - 1U) }

struct style_expansion {
	const char *name;
	uint8_t length;
	uint8_t kind;
	uint8_t count;
	struct style_longhand longhands[STYLE_SPLIT_MAX];
};

static const struct style_expansion style_expansions[] = {
	{ "border", 6, STYLE_KIND_EDGES, 12, {
	    STYLE_LONGHAND("border-top-width"), STYLE_LONGHAND("border-right-width"), STYLE_LONGHAND("border-bottom-width"), STYLE_LONGHAND("border-left-width"),
	    STYLE_LONGHAND("border-top-style"), STYLE_LONGHAND("border-right-style"), STYLE_LONGHAND("border-bottom-style"), STYLE_LONGHAND("border-left-style"),
	    STYLE_LONGHAND("border-top-color"), STYLE_LONGHAND("border-right-color"), STYLE_LONGHAND("border-bottom-color"), STYLE_LONGHAND("border-left-color") } },
	{ "border-inline", 13, STYLE_KIND_EDGES, 6, {
	    STYLE_LONGHAND("border-inline-start-width"), STYLE_LONGHAND("border-inline-end-width"),
	    STYLE_LONGHAND("border-inline-start-style"), STYLE_LONGHAND("border-inline-end-style"),
	    STYLE_LONGHAND("border-inline-start-color"), STYLE_LONGHAND("border-inline-end-color") } },
	{ "border-block", 12, STYLE_KIND_EDGES, 6, {
	    STYLE_LONGHAND("border-block-start-width"), STYLE_LONGHAND("border-block-end-width"),
	    STYLE_LONGHAND("border-block-start-style"), STYLE_LONGHAND("border-block-end-style"),
	    STYLE_LONGHAND("border-block-start-color"), STYLE_LONGHAND("border-block-end-color") } },
	{ "margin", 6, STYLE_KIND_FOUR, 4, { STYLE_LONGHAND("margin-top"), STYLE_LONGHAND("margin-right"), STYLE_LONGHAND("margin-bottom"), STYLE_LONGHAND("margin-left") } },
	{ "padding", 7, STYLE_KIND_FOUR, 4, { STYLE_LONGHAND("padding-top"), STYLE_LONGHAND("padding-right"), STYLE_LONGHAND("padding-bottom"), STYLE_LONGHAND("padding-left") } },
	{ "inset", 5, STYLE_KIND_FOUR, 4, { STYLE_LONGHAND("top"), STYLE_LONGHAND("right"), STYLE_LONGHAND("bottom"), STYLE_LONGHAND("left") } },
	{ "border-width", 12, STYLE_KIND_FOUR, 4, { STYLE_LONGHAND("border-top-width"), STYLE_LONGHAND("border-right-width"), STYLE_LONGHAND("border-bottom-width"), STYLE_LONGHAND("border-left-width") } },
	{ "border-style", 12, STYLE_KIND_FOUR, 4, { STYLE_LONGHAND("border-top-style"), STYLE_LONGHAND("border-right-style"), STYLE_LONGHAND("border-bottom-style"), STYLE_LONGHAND("border-left-style") } },
	{ "border-color", 12, STYLE_KIND_FOUR, 4, { STYLE_LONGHAND("border-top-color"), STYLE_LONGHAND("border-right-color"), STYLE_LONGHAND("border-bottom-color"), STYLE_LONGHAND("border-left-color") } },
	{ "outline", 7, STYLE_KIND_OUTLINE, 3, { STYLE_LONGHAND("outline-color"), STYLE_LONGHAND("outline-style"), STYLE_LONGHAND("outline-width") } },
	{ "border-top", 10, STYLE_KIND_EDGE, 3, { STYLE_LONGHAND("border-top-width"), STYLE_LONGHAND("border-top-style"), STYLE_LONGHAND("border-top-color") } },
	{ "border-right", 12, STYLE_KIND_EDGE, 3, { STYLE_LONGHAND("border-right-width"), STYLE_LONGHAND("border-right-style"), STYLE_LONGHAND("border-right-color") } },
	{ "border-bottom", 13, STYLE_KIND_EDGE, 3, { STYLE_LONGHAND("border-bottom-width"), STYLE_LONGHAND("border-bottom-style"), STYLE_LONGHAND("border-bottom-color") } },
	{ "border-left", 11, STYLE_KIND_EDGE, 3, { STYLE_LONGHAND("border-left-width"), STYLE_LONGHAND("border-left-style"), STYLE_LONGHAND("border-left-color") } },
	{ "border-inline-start", 19, STYLE_KIND_EDGE, 3, { STYLE_LONGHAND("border-inline-start-width"), STYLE_LONGHAND("border-inline-start-style"), STYLE_LONGHAND("border-inline-start-color") } },
	{ "border-inline-end", 17, STYLE_KIND_EDGE, 3, { STYLE_LONGHAND("border-inline-end-width"), STYLE_LONGHAND("border-inline-end-style"), STYLE_LONGHAND("border-inline-end-color") } },
	{ "border-block-start", 18, STYLE_KIND_EDGE, 3, { STYLE_LONGHAND("border-block-start-width"), STYLE_LONGHAND("border-block-start-style"), STYLE_LONGHAND("border-block-start-color") } },
	{ "border-block-end", 16, STYLE_KIND_EDGE, 3, { STYLE_LONGHAND("border-block-end-width"), STYLE_LONGHAND("border-block-end-style"), STYLE_LONGHAND("border-block-end-color") } },
	{ "margin-inline", 13, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("margin-inline-start"), STYLE_LONGHAND("margin-inline-end") } },
	{ "margin-block", 12, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("margin-block-start"), STYLE_LONGHAND("margin-block-end") } },
	{ "padding-inline", 14, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("padding-inline-start"), STYLE_LONGHAND("padding-inline-end") } },
	{ "padding-block", 13, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("padding-block-start"), STYLE_LONGHAND("padding-block-end") } },
	{ "inset-inline", 12, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("inset-inline-start"), STYLE_LONGHAND("inset-inline-end") } },
	{ "inset-block", 11, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("inset-block-start"), STYLE_LONGHAND("inset-block-end") } },
	{ "border-inline-width", 19, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("border-inline-start-width"), STYLE_LONGHAND("border-inline-end-width") } },
	{ "border-block-width", 18, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("border-block-start-width"), STYLE_LONGHAND("border-block-end-width") } },
	{ "border-inline-style", 19, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("border-inline-start-style"), STYLE_LONGHAND("border-inline-end-style") } },
	{ "border-block-style", 18, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("border-block-start-style"), STYLE_LONGHAND("border-block-end-style") } },
	{ "border-inline-color", 19, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("border-inline-start-color"), STYLE_LONGHAND("border-inline-end-color") } },
	{ "border-block-color", 18, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("border-block-start-color"), STYLE_LONGHAND("border-block-end-color") } },
	{ "overflow", 8, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("overflow-x"), STYLE_LONGHAND("overflow-y") } },
	{ "gap", 3, STYLE_KIND_TWO, 2, { STYLE_LONGHAND("row-gap"), STYLE_LONGHAND("column-gap") } },
};

#define STYLE_EXPANSION_COUNT	(sizeof(style_expansions) / sizeof(style_expansions[0]))

/* A part of a shorthand's value as a longhand takes it: characters of the value, or a word of its own. */
struct style_piece {
	const uint16_t *units;
	size_t length;
	const char *literal;
};

/* The strings a shorthand's value is split into (their names, then their values, each kept alive). */
struct style_split {
	struct vm_cell *roots[STYLE_SPLIT_MAX * 2U];
	unsigned rooted;
};

/* A name's characters, to tell quickly which longhand it is (a name of wide characters is none). */
struct style_probe {
	const unsigned char *bytes;
	size_t length;
};

/* Reads a name's characters. */
static void
style_probe_set(
	struct style_probe *probe,
	const struct vm_string *name)
{
	probe->length = name->length;
	probe->bytes = NULL;
	if ((name->flags & VM_STRING_WIDE) == 0 && name->length != 0)
		probe->bytes = vm_string_latin1(name);
}

/* Tells whether a probed name is a longhand's. */
static int
style_probe_is(
	const struct style_probe *probe,
	const struct style_longhand *longhand)
{
	if (probe->bytes == NULL || probe->length != longhand->length ||
	    probe->bytes[0] != (unsigned char)longhand->name[0] ||
	    probe->bytes[longhand->length - 1U] != (unsigned char)longhand->name[longhand->length - 1U])
		return 0;
	return memcmp(probe->bytes, longhand->name, longhand->length) == 0;
}

/* Finds the shorthand a name is, or NULL for another property. */
static const struct style_expansion *
style_expansion_of(
	const struct vm_string *name)
{
	const struct style_expansion *row;
	const unsigned char *bytes;
	size_t index;

	/* A shorthand's name is not short, and starts like few names. */
	if (name->length < 3U || name->length > 19U || (name->flags & VM_STRING_WIDE) != 0)
		return NULL;
	bytes = vm_string_latin1(name);
	if (bytes[0] != 'b' && bytes[0] != 'm' && bytes[0] != 'p' && bytes[0] != 'i' && bytes[0] != 'o' && bytes[0] != 'g')
		return NULL;
	for (index = 0; index < STYLE_EXPANSION_COUNT; index++) {
		row = &style_expansions[index];
		if (row->length == name->length && (unsigned char)row->name[0] == bytes[0] &&
		    memcmp(bytes, row->name, row->length) == 0)
			return row;
	}
	return NULL;
}

/* Tells which longhand of a shorthand a probed name is (-1 when it is none). */
static int
style_probe_member(
	const struct style_expansion *expansion,
	const struct style_probe *probe)
{
	unsigned at;

	for (at = 0; at < expansion->count; at++) {
		if (style_probe_is(probe, &expansion->longhands[at]))
			return (int)at;
	}
	return -1;
}

/* Tells which longhand of a shorthand a name is (-1 when it is none). */
static int
style_expansion_member(
	const struct style_expansion *expansion,
	const struct vm_string *name)
{
	struct style_probe probe;

	style_probe_set(&probe, name);
	return style_probe_member(expansion, &probe);
}

/* Tells whether characters begin with a prefix (the prefix is a string literal). */
#define STYLE_BYTES_START(bytes, length, prefix) \
	((length) >= sizeof(prefix) - 1U && memcmp((bytes), (prefix), sizeof(prefix) - 1U) == 0)

/* Tells whether characters are a word (the word is a string literal). */
#define STYLE_BYTES_ARE(bytes, length, word) \
	((length) == sizeof(word) - 1U && memcmp((bytes), (word), sizeof(word) - 1U) == 0)

/*
 * Tells which family of shorthands a name may be a longhand of (most names are of none).  Every longhand of a
 * shorthand, and every smaller shorthand it covers, must be of the shorthand's family: the writes of only what
 * changed and the search for covered declarations rely on it.
 */
static uint8_t
style_name_family(
	const struct vm_string *name)
{
	const unsigned char *bytes;
	size_t length;

	length = name->length;
	if (length < 3U || length > 25U || (name->flags & VM_STRING_WIDE) != 0)
		return STYLE_FAMILY_NONE;
	bytes = vm_string_latin1(name);
	switch (bytes[0]) {
	case 'b':
		if (STYLE_BYTES_START(bytes, length, "border-"))
			return STYLE_FAMILY_BORDER;
		return STYLE_BYTES_ARE(bytes, length, "bottom") ? STYLE_FAMILY_INSET : STYLE_FAMILY_NONE;
	case 'c':
		return STYLE_BYTES_ARE(bytes, length, "column-gap") ? STYLE_FAMILY_GAP : STYLE_FAMILY_NONE;
	case 'i':
		return STYLE_BYTES_START(bytes, length, "inset-") ? STYLE_FAMILY_INSET : STYLE_FAMILY_NONE;
	case 'l':
		return STYLE_BYTES_ARE(bytes, length, "left") ? STYLE_FAMILY_INSET : STYLE_FAMILY_NONE;
	case 'm':
		return STYLE_BYTES_START(bytes, length, "margin-") ? STYLE_FAMILY_MARGIN : STYLE_FAMILY_NONE;
	case 'o':
		if (STYLE_BYTES_START(bytes, length, "outline-"))
			return STYLE_FAMILY_OUTLINE;
		return STYLE_BYTES_START(bytes, length, "overflow-") ? STYLE_FAMILY_OVERFLOW : STYLE_FAMILY_NONE;
	case 'p':
		return STYLE_BYTES_START(bytes, length, "padding-") ? STYLE_FAMILY_PADDING : STYLE_FAMILY_NONE;
	case 'r':
		if (STYLE_BYTES_ARE(bytes, length, "right"))
			return STYLE_FAMILY_INSET;
		return STYLE_BYTES_ARE(bytes, length, "row-gap") ? STYLE_FAMILY_GAP : STYLE_FAMILY_NONE;
	case 't':
		return STYLE_BYTES_ARE(bytes, length, "top") ? STYLE_FAMILY_INSET : STYLE_FAMILY_NONE;
	default:
		return STYLE_FAMILY_NONE;
	}
}

/* Tells which family a shorthand's longhands are of. */
static uint8_t
style_expansion_family(
	const struct style_expansion *expansion)
{
	switch (expansion->name[0]) {
	case 'b':
		return STYLE_FAMILY_BORDER;
	case 'g':
		return STYLE_FAMILY_GAP;
	case 'i':
		return STYLE_FAMILY_INSET;
	case 'm':
		return STYLE_FAMILY_MARGIN;
	case 'p':
		return STYLE_FAMILY_PADDING;
	default:
		return expansion->name[1] == 'u' ? STYLE_FAMILY_OUTLINE : STYLE_FAMILY_OVERFLOW;
	}
}

/* Tells whether two shorthands have a longhand in common (a shorthand has all of its own). */
static int
style_expansion_overlaps(
	const struct style_expansion *expansion,
	const struct style_expansion *other)
{
	unsigned at;
	unsigned in;

	if (expansion == other)
		return 1;
	for (at = 0; at < other->count; at++) {
		for (in = 0; in < expansion->count; in++) {
			if (other->longhands[at].length == expansion->longhands[in].length &&
			    strcmp(other->longhands[at].name, expansion->longhands[in].name) == 0)
				return 1;
		}
	}
	return 0;
}

/* Tells whether a name is another shorthand all of whose longhands are a shorthand's. */
static int
style_expansion_covers(
	const struct style_expansion *expansion,
	const struct vm_string *name)
{
	const struct style_expansion *other;
	unsigned at;
	unsigned in;
	int found;

	other = style_expansion_of(name);
	if (other == NULL || other == expansion)
		return 0;
	for (at = 0; at < other->count; at++) {
		found = 0;
		for (in = 0; in < expansion->count; in++) {
			if (other->longhands[at].length == expansion->longhands[in].length &&
			    strcmp(other->longhands[at].name, expansion->longhands[in].name) == 0)
				found = 1;
		}
		if (!found)
			return 0;
	}
	return 1;
}

/* Lower-cases an ASCII letter. */
static uint16_t
style_lower(
	uint16_t unit)
{
	if (unit >= 'A' && unit <= 'Z')
		return (uint16_t)(unit + 0x20U);
	return unit;
}

/* Tells whether characters are a word, ignoring the case of ASCII letters. */
static int
style_units_is(
	const uint16_t *units,
	size_t length,
	const char *word)
{
	size_t index;

	if (strlen(word) != length)
		return 0;
	for (index = 0; index < length; index++) {
		if (style_lower(units[index]) != (uint16_t)(unsigned char)word[index])
			return 0;
	}
	return 1;
}

/* Tells whether characters begin with a prefix, ignoring the case of ASCII letters. */
static int
style_units_starts(
	const uint16_t *units,
	size_t length,
	const char *prefix)
{
	size_t index;
	size_t size;

	size = strlen(prefix);
	if (length < size)
		return 0;
	for (index = 0; index < size; index++) {
		if (style_lower(units[index]) != (uint16_t)(unsigned char)prefix[index])
			return 0;
	}
	return 1;
}

/* Tells whether a value has var(), env(), attr() or a comment, which a longhand cannot be cut out of. */
static int
style_units_dynamic(
	const uint16_t *units,
	size_t length)
{
	size_t index;
	uint16_t unit;

	for (index = 0; index < length; index++) {
		/* Only these letters (and the slash) begin what is looked for. */
		unit = style_lower(units[index]);
		if (unit != 'v' && unit != 'e' && unit != 'a' && unit != '/')
			continue;
		if (style_units_starts(units + index, length - index, "var(") ||
		    style_units_starts(units + index, length - index, "env(") ||
		    style_units_starts(units + index, length - index, "attr(") ||
		    (units[index] == '/' && index + 1U < length && units[index + 1U] == '*'))
			return 1;
	}
	return 0;
}

/* Tells whether a value is a CSS-wide keyword. */
static int
style_units_wide(
	const uint16_t *units,
	size_t length)
{
	uint16_t first;

	/* Only a word of at least five letters, and not many begin alike. */
	if (length < 5U || length > 12U)
		return 0;
	first = style_lower(units[0]);
	if (first != 'i' && first != 'u' && first != 'r')
		return 0;
	return style_units_is(units, length, "inherit") || style_units_is(units, length, "initial") ||
	    style_units_is(units, length, "unset") || style_units_is(units, length, "revert") ||
	    style_units_is(units, length, "revert-layer");
}

/*
 * Cuts a value into its top-level components: runs of characters between
 * whitespace outside parentheses, brackets, braces and strings.  The count
 * is one more than the limit for a value with more components.
 */
static size_t
style_units_parts(
	const uint16_t *units,
	size_t length,
	size_t limit,
	size_t *starts,
	size_t *ends)
{
	size_t count;
	size_t at;
	size_t depth;
	uint16_t quote;
	uint16_t unit;

	count = 0;
	at = 0;
	depth = 0;
	quote = 0;
	while (at < length) {
		while (at < length && style_is_space(units[at]))
			at++;
		if (at >= length)
			break;
		if (count == limit)
			return limit + 1U;
		starts[count] = at;
		while (at < length && (depth > 0 || quote != 0 || !style_is_space(units[at]))) {
			unit = units[at];
			if (quote != 0) {
				if (unit == '\\' && at + 1U < length)
					at++;
				else if (unit == quote)
					quote = 0;
			} else if (unit == '"' || unit == '\'') {
				quote = unit;
			} else if (unit == '(' || unit == '[' || unit == '{') {
				depth++;
			} else if ((unit == ')' || unit == ']' || unit == '}') && depth > 0) {
				depth--;
			}
			at++;
		}
		ends[count] = at;
		count++;
	}
	return count;
}

/* Tells which part of a border or outline a component is: 0 width, 1 style, 2 color. */
static int
style_units_border_part(
	const uint16_t *units,
	size_t length,
	int outline)
{
	static const char *const styles[] = {
		"none", "hidden", "dotted", "dashed", "solid", "double", "groove", "ridge", "inset", "outset", NULL
	};
	size_t index;

	for (index = 0; styles[index] != NULL; index++) {
		if (style_units_is(units, length, styles[index]))
			return 1;
	}
	if (outline && style_units_is(units, length, "auto"))
		return 1;
	if (style_units_is(units, length, "thin") || style_units_is(units, length, "medium") || style_units_is(units, length, "thick"))
		return 0;
	if ((units[0] >= '0' && units[0] <= '9') || units[0] == '.' || units[0] == '+' || units[0] == '-' ||
	    style_units_starts(units, length, "calc(") || style_units_starts(units, length, "min(") ||
	    style_units_starts(units, length, "max(") || style_units_starts(units, length, "clamp("))
		return 0;
	return 2;
}

/*
 * Plans how a shorthand's value is shared among its longhands.  It tells
 * whether the value can be split: not when it has var() and the like, has
 * too many or two of one kind of component.
 */
static int
style_expand_plan(
	const struct style_expansion *expansion,
	const uint16_t *units,
	size_t length,
	struct style_piece *out)
{
	static const char *const defaults[3] = { "medium", "none", "currentcolor" };
	size_t starts[STYLE_PARTS_MAX];
	size_t ends[STYLE_PARTS_MAX];
	struct style_piece found[3];
	struct style_piece part[STYLE_PARTS_MAX];
	size_t count;
	size_t at;
	unsigned sides;
	unsigned side;
	unsigned slot;
	int outline;
	int kind;

	/* A value that is empty or made at run time stays whole. */
	if (length == 0 || style_units_dynamic(units, length))
		return 0;
	count = style_units_parts(units, length, STYLE_PARTS_MAX, starts, ends);
	if (count == 0 || count > STYLE_PARTS_MAX)
		return 0;
	for (at = 0; at < count; at++) {
		part[at].units = units + starts[at];
		part[at].length = ends[at] - starts[at];
		part[at].literal = NULL;
	}

	/* A CSS-wide keyword is every longhand's. */
	if (count == 1 && style_units_wide(units + starts[0], ends[0] - starts[0])) {
		for (at = 0; at < expansion->count; at++)
			out[at] = part[0];
		return 1;
	}

	/* The sides of a box take one to four values. */
	if (expansion->kind == STYLE_KIND_FOUR) {
		out[0] = part[0];
		out[1] = count >= 2U ? part[1] : part[0];
		out[2] = count >= 3U ? part[2] : part[0];
		out[3] = count == 4U ? part[3] : out[1];
		return 1;
	}

	/* Two longhands take one or two. */
	if (expansion->kind == STYLE_KIND_TWO) {
		if (count > 2U)
			return 0;
		out[0] = part[0];
		out[1] = count == 2U ? part[1] : part[0];
		return 1;
	}

	/* A border or an outline takes one of each kind in any order. */
	if (count > 3U)
		return 0;
	outline = expansion->kind == STYLE_KIND_OUTLINE;
	for (slot = 0; slot < 3U; slot++) {
		found[slot].units = NULL;
		found[slot].length = 0;
		found[slot].literal = outline ? "initial" : defaults[slot];
	}
	for (at = 0; at < count; at++) {
		kind = style_units_border_part(part[at].units, part[at].length, outline);
		if (found[kind].units != NULL)
			return 0;
		found[kind] = part[at];
	}
	if (outline) {
		out[0] = found[2];
		out[1] = found[1];
		out[2] = found[0];
		return 1;
	}
	sides = expansion->count / 3U;
	for (side = 0; side < sides; side++) {
		out[side] = found[0];
		out[sides + side] = found[1];
		out[sides * 2U + side] = found[2];
	}
	return 1;
}

/* Releases the strings of a split. */
static void
style_split_release(
	struct vm_realm *realm,
	struct style_split *split)
{
	while (split->rooted != 0U) {
		split->rooted--;
		vm_heap_remove_root(realm->heap, &split->roots[split->rooted]);
	}
}

/* The name of a split's longhand. */
static struct vm_string *
style_split_name(
	const struct style_split *split,
	unsigned at)
{
	return (struct vm_string *)split->roots[at * 2U];
}

/* The value of a split's longhand. */
static struct vm_string *
style_split_value(
	const struct style_split *split,
	unsigned at)
{
	return (struct vm_string *)split->roots[at * 2U + 1U];
}

/*
 * Splits a shorthand's value into the strings its longhands take.  *ok is 0
 * (and the split holds nothing the caller must release) when the value
 * stays whole: it cannot be split, or a longhand would not read back.
 */
static int
style_split_make(
	struct vm_realm *realm,
	const struct style_expansion *expansion,
	const struct vm_string *value,
	struct style_split *split,
	int *ok)
{
	struct style_piece pieces[STYLE_SPLIT_MAX];
	struct vm_string *atom;
	struct vm_string *string;
	struct wb_units source;
	unsigned at;
	int valid;
	int status;

	/* The value's characters, and the plan. */
	*ok = 0;
	split->rooted = 0;
	wb_units_init(&source);
	status = vm_string_append_units(value, &source);
	if (status != 0) {
		wb_units_release(&source);
		return status;
	}
	if (!style_expand_plan(expansion, source.data, source.length, pieces)) {
		wb_units_release(&source);
		return 0;
	}

	/* Places for every name and value, kept alive until the caller is done. */
	for (at = 0; at < (unsigned)expansion->count * 2U; at++) {
		split->roots[at] = NULL;
		status = vm_heap_add_root(realm->heap, &split->roots[at]);
		if (status != 0)
			goto failed;
		split->rooted++;
	}

	/* Each longhand's name and value. */
	for (at = 0; at < expansion->count; at++) {
		atom = vm_atom_from_ascii(realm->heap, expansion->longhands[at].name);
		if (atom == NULL) {
			status = ENOMEM;
			goto failed;
		}
		split->roots[at * 2U] = &atom->cell;
		if (pieces[at].literal != NULL)
			string = vm_string_from_latin1(realm->heap, (const unsigned char *)pieces[at].literal, strlen(pieces[at].literal));
		else
			string = vm_string_from_units(realm->heap, pieces[at].units, pieces[at].length);
		if (string == NULL) {
			status = ENOMEM;
			goto failed;
		}
		split->roots[at * 2U + 1U] = &string->cell;
	}
	wb_units_release(&source);

	/* Every one must be a declaration the engine reads, or the value stays whole. */
	for (at = 0; at < expansion->count; at++) {
		status = style_valid(realm, style_split_name(split, at), style_split_value(split, at), &valid);
		if (status != 0) {
			style_split_release(realm, split);
			return status;
		}
		if (!valid) {
			style_split_release(realm, split);
			return 0;
		}
	}

	/* Succeeded: the split is made. */
	*ok = 1;
	return 0;

failed:
	/* Nothing is kept of a failed split. */
	wb_units_release(&source);
	style_split_release(realm, split);
	return status;
}

/* Appends the characters of a word. */
static int
style_append_ascii(
	struct wb_units *units,
	const char *word)
{
	size_t length;
	size_t at;
	int status;

	length = strlen(word);
	status = wb_units_reserve(units, length);
	if (status != 0)
		return status;
	for (at = 0; at < length; at++)
		units->data[units->length + at] = (uint16_t)(unsigned char)word[at];
	units->length += length;
	return 0;
}

static const uint16_t style_colon_space[2] = {':', ' '};

/* A run of characters of a value. */
struct style_view {
	const uint16_t *data;
	size_t length;
};

/* Tells whether two runs of characters are the same. */
static int
style_view_same(
	const struct style_view *left,
	const struct style_view *right)
{
	size_t index;

	if (left->length != right->length)
		return 0;
	for (index = 0; index < left->length; index++) {
		if (left->data[index] != right->data[index])
			return 0;
	}
	return 1;
}

/* Tells whether a run of characters is the word exactly (as the split writes it). */
static int
style_view_is_exactly(
	const struct style_view *view,
	const char *word)
{
	size_t index;

	if (strlen(word) != view->length)
		return 0;
	for (index = 0; index < view->length; index++) {
		if (view->data[index] != (uint16_t)(unsigned char)word[index])
			return 0;
	}
	return 1;
}

/* Appends a component of a shorthand's value, after a space unless it is the first (the value starts at base). */
static int
style_append_part(
	struct wb_units *units,
	size_t base,
	const struct style_view *part)
{
	static const uint16_t space = ' ';
	int status;

	status = 0;
	if (units->length != base)
		status = wb_units_append(units, &space, 1);
	if (status == 0)
		status = wb_units_append(units, part->data, part->length);
	return status;
}

/* The characters the values of a join are read into when they are narrow (more are made room for). */
#define STYLE_JOIN_ROOM		512U

/*
 * Puts the values of a shorthand's longhands together as the shorthand's
 * value, appended to units (where the value starts at base).  *ok is 0 (and
 * units is as it was) when they cannot be put together: a value has several
 * components or is made at run time, CSS-wide keywords differ from the
 * others, or nothing is left to write.  *omitted is 1 when a longhand that
 * the shorthand's value leaves out is not what the value would give it.
 * *check is 1 when the style engine may not read the shorthand with the
 * value the longhands do (a box's sides and a pair take what each of them
 * does, other than a CSS-wide keyword).
 */
static int
style_expansion_join(
	const struct style_expansion *expansion,
	struct vm_string *const *values,
	struct wb_units *out,
	size_t base,
	int *ok,
	int *omitted,
	int *check)
{
	struct style_view part[STYLE_SPLIT_MAX];
	uint8_t same[STYLE_SPLIT_MAX];
	uint16_t room[STYLE_JOIN_ROOM];
	uint16_t *spare;
	uint16_t *fill;
	const unsigned char *narrow;
	const struct style_view *width;
	const struct style_view *style;
	const struct style_view *color;
	size_t starts[STYLE_PARTS_MAX];
	size_t ends[STYLE_PARTS_MAX];
	size_t need;
	size_t index;
	unsigned count;
	unsigned sides;
	unsigned at;
	unsigned side;
	int wide;
	int equal;
	int status;

	/* Each value's characters: a wide string's own, a narrow one's in room. */
	*ok = 0;
	*omitted = 0;
	*check = 1;
	count = expansion->count;
	need = 0;
	for (at = 0; at < count; at++) {
		if ((values[at]->flags & VM_STRING_WIDE) == 0)
			need += values[at]->length;
	}
	spare = NULL;
	fill = room;
	if (need > STYLE_JOIN_ROOM) {
		spare = malloc(need * sizeof(*spare));
		if (spare == NULL)
			return ENOMEM;
		fill = spare;
	}
	for (at = 0; at < count; at++) {
		if ((values[at]->flags & VM_STRING_WIDE) != 0) {
			part[at].data = vm_string_units(values[at]);
		} else {
			narrow = vm_string_latin1(values[at]);
			for (index = 0; index < values[at]->length; index++)
				fill[index] = narrow[index];
			part[at].data = fill;
			fill += values[at]->length;
		}
		part[at].length = values[at]->length;
	}

	/* One component each, and none made at run time (a value the same as an earlier one is looked at once, and says which it is: same[]). */
	status = 0;
	wide = 0;
	for (at = 0; at < count; at++) {
		if (part[at].length == 0)
			goto cleanup;
		for (side = 0; side < at; side++) {
			if (same[side] == side && style_view_same(&part[side], &part[at]))
				break;
		}
		same[at] = (uint8_t)side;
		if (side < at) {
			if (style_units_wide(part[at].data, part[at].length))
				wide++;
			continue;
		}
		if (style_units_dynamic(part[at].data, part[at].length))
			goto cleanup;
		if (style_units_parts(part[at].data, part[at].length, 1, starts, ends) != 1U)
			goto cleanup;
		if (style_units_wide(part[at].data, part[at].length))
			wide++;
	}

	/* Only a CSS-wide keyword, or a border's or an outline's value, may be one the engine does not read. */
	if (wide == 0 && (expansion->kind == STYLE_KIND_FOUR || expansion->kind == STYLE_KIND_TWO))
		*check = 0;

	/* A CSS-wide keyword is the shorthand's value when every longhand has it (an outline's longhands that are not set are "initial"). */
	if (wide != 0) {
		equal = 1;
		for (at = 1; at < count; at++) {
			if (same[at] != 0U)
				equal = 0;
		}
		if (equal && wide == (int)count) {
			status = wb_units_append(out, part[0].data, part[0].length);
			*ok = status == 0;
			goto cleanup;
		}
		if (expansion->kind != STYLE_KIND_OUTLINE)
			goto cleanup;
		for (at = 0; at < count; at++) {
			if (style_units_wide(part[at].data, part[at].length) && !style_units_is(part[at].data, part[at].length, "initial"))
				goto cleanup;
		}
	}

	/* The sides of a box in the shortest form. */
	if (expansion->kind == STYLE_KIND_FOUR) {
		status = style_append_part(out, base, &part[0]);
		if (status == 0 && same[1] != same[3]) {
			status = style_append_part(out, base, &part[1]);
			if (status == 0)
				status = style_append_part(out, base, &part[2]);
			if (status == 0)
				status = style_append_part(out, base, &part[3]);
		} else if (status == 0 && same[0] != same[2]) {
			status = style_append_part(out, base, &part[1]);
			if (status == 0)
				status = style_append_part(out, base, &part[2]);
		} else if (status == 0 && same[0] != same[1]) {
			status = style_append_part(out, base, &part[1]);
		}
		*ok = status == 0;
		goto cleanup;
	}

	/* Two longhands the same take one. */
	if (expansion->kind == STYLE_KIND_TWO) {
		status = style_append_part(out, base, &part[0]);
		if (status == 0 && same[0] != same[1])
			status = style_append_part(out, base, &part[1]);
		*ok = status == 0;
		goto cleanup;
	}

	/* An outline's color, style and width, each unless it is the initial one. */
	if (expansion->kind == STYLE_KIND_OUTLINE) {
		for (at = 0; at < 3U && status == 0; at++) {
			if (!style_units_is(part[at].data, part[at].length, "initial"))
				status = style_append_part(out, base, &part[at]);
			else if (!style_view_is_exactly(&part[at], "initial"))
				*omitted = 1;
		}
		*ok = status == 0 && out->length != base;
		goto cleanup;
	}

	/* A border takes the same width, style and color on every side it sets. */
	sides = count / 3U;
	for (side = 1; side < sides; side++) {
		if (same[0] != same[side] ||
		    same[sides] != same[sides + side] ||
		    same[sides * 2U] != same[sides * 2U + side])
			goto cleanup;
	}
	width = &part[0];
	style = &part[sides];
	color = &part[sides * 2U];
	if (!style_units_is(width->data, width->length, "medium"))
		status = style_append_part(out, base, width);
	else if (!style_view_is_exactly(width, "medium"))
		*omitted = 1;
	if (status == 0 && !style_units_is(style->data, style->length, "none"))
		status = style_append_part(out, base, style);
	else if (status == 0 && !style_view_is_exactly(style, "none"))
		*omitted = 1;
	if (status == 0 && !style_units_is(color->data, color->length, "currentcolor"))
		status = style_append_part(out, base, color);
	else if (status == 0 && !style_view_is_exactly(color, "currentcolor"))
		*omitted = 1;
	*ok = status == 0 && out->length != base;

cleanup:
	/* A value that cannot be put together leaves nothing written. */
	free(spare);
	if (!*ok)
		out->length = base;
	if (status != 0)
		return status;
	return 0;
}

/* The window's memory of the style engine's answers (made when it is first needed). */
static struct style_memo *
style_memo_of(
	struct vm_realm *realm)
{
	struct bind_window *window;

	window = bind_window_of(realm);
	if (window == NULL)
		return NULL;
	if (window->style_memo == NULL)
		window->style_memo = calloc(1, sizeof(*window->style_memo));
	return window->style_memo;
}

/*
 * Makes the key of the values of a shorthand's longhands: each one's length
 * and then its characters.  *length is 0 when the values are too long to be
 * a key.
 */
static uint32_t
style_join_key(
	const struct style_expansion *expansion,
	struct vm_string *const *values,
	uint16_t *key,
	size_t *length)
{
	const unsigned char *narrow;
	const struct vm_string *value;
	const uint16_t *wide;
	uint32_t hash;
	size_t used;
	size_t index;
	unsigned at;

	used = 0;
	hash = 2166136261U;
	for (at = 0; at < expansion->count; at++) {
		value = values[at];
		if (value->length >= STYLE_JOIN_KEY_UNITS - used) {
			*length = 0;
			return 0;
		}
		key[used] = (uint16_t)value->length;
		hash = (hash ^ key[used++]) * 16777619U;
		if ((value->flags & VM_STRING_WIDE) != 0) {
			wide = vm_string_units(value);
			for (index = 0; index < value->length; index++) {
				key[used + index] = wide[index];
				hash = (hash ^ wide[index]) * 16777619U;
			}
		} else {
			narrow = vm_string_latin1(value);
			for (index = 0; index < value->length; index++) {
				key[used + index] = narrow[index];
				hash = (hash ^ narrow[index]) * 16777619U;
			}
		}
		used += value->length;
	}
	*length = used;
	return hash;
}

/*
 * Puts the values of a shorthand's longhands together as the shorthand's
 * value, appended to out, as style_expansion_join does, and also tells
 * (*ok) whether the style engine reads the shorthand with that value: the
 * declaration is the text from start on (the name, a colon and a space,
 * then the value).  The answer depends on the values' characters alone, so
 * the window keeps it.
 */
static int
style_expansion_make(
	struct vm_realm *realm,
	const struct style_expansion *expansion,
	struct vm_string *const *values,
	struct wb_units *out,
	size_t start,
	int *ok,
	int *omitted)
{
	uint16_t key[STYLE_JOIN_KEY_UNITS];
	struct style_join_entry *entry;
	struct style_memo *memo;
	size_t key_length;
	size_t base;
	uint32_t hash;
	int check;
	int valid;
	int status;

	/* What the window remembers of these values. */
	base = out->length;
	*omitted = 0;
	entry = NULL;
	memo = style_memo_of(realm);
	if (memo != NULL) {
		hash = style_join_key(expansion, values, key, &key_length);
		if (key_length != 0) {
			hash ^= (uint32_t)(expansion - style_expansions) * 2654435761U;
			entry = &memo->joins[hash & (STYLE_JOIN_ENTRIES - 1U)];
			if (entry->key_length == key_length && entry->row == (uint8_t)(expansion - style_expansions) &&
			    memcmp(entry->key, key, key_length * sizeof(uint16_t)) == 0) {
				*ok = entry->result;
				*omitted = entry->omitted;
				if (entry->result == 0)
					return 0;
				return wb_units_append(out, entry->text, entry->text_length);
			}
		}
	}

	/* The value, and the engine reading it (the longhands may have values the shorthand does not take). */
	status = style_expansion_join(expansion, values, out, base, ok, omitted, &check);
	if (status != 0)
		return status;
	valid = 1;
	if (*ok && check)
		status = style_valid_text(realm, out->data + start, out->length - start, &valid);
	if (status != 0)
		return status;
	if (*ok && !valid) {
		*ok = 0;
		out->length = base;
	}

	/* Remembered when it is short enough. */
	if (entry != NULL && (!*ok || out->length - base <= STYLE_JOIN_TEXT_UNITS)) {
		entry->key_length = (uint16_t)key_length;
		entry->row = (uint8_t)(expansion - style_expansions);
		memcpy(entry->key, key, key_length * sizeof(uint16_t));
		entry->result = (uint8_t)(*ok != 0);
		entry->omitted = (uint8_t)(*ok != 0 && *omitted != 0);
		entry->text_length = 0;
		if (*ok) {
			entry->text_length = (uint16_t)(out->length - base);
			memcpy(entry->text, out->data + base, entry->text_length * sizeof(uint16_t));
		}
	}
	return 0;
}

/*
 * Finds the values of a shorthand's longhands in declarations.  *complete
 * is 1 when every longhand is there, none of them is taken (consumed, when
 * given), they have the same priority (which is *important) and no
 * declaration of a shorthand that sets any of them stands among them (it
 * would be put before the ones after it).  The places (when given) are
 * those of the first declarations of the longhands, and the families (when
 * given) are those of the declarations' names.  The longhands may be known
 * to start at a place (from, or UINT32_MAX), which is looked at before the
 * whole list is.
 */
static void
style_expansion_gather(
	const struct style_list *list,
	const struct style_expansion *expansion,
	const uint8_t *consumed,
	const uint8_t *families,
	uint32_t from,
	struct vm_string **values,
	uint32_t *places,
	int *important,
	int *complete)
{
	struct style_probe probe;
	const struct style_expansion *other;
	const struct vm_string *name;
	uint32_t found[STYLE_SPLIT_MAX];
	uint32_t index;
	uint32_t first;
	uint32_t last;
	unsigned filled;
	unsigned at;
	uint8_t family;
	int slot;
	int priority;

	*complete = 0;
	*important = 0;

	/* The longhands in the order of the table, from a place (a property is declared once), are the first declarations of them. */
	family = style_expansion_family(expansion);
	filled = 0;
	if (from != UINT32_MAX && families != NULL && from <= list->names->length &&
	    list->names->length - from >= expansion->count) {
		for (at = 0; at < expansion->count; at++) {
			if (families[from + at] != family)
				break;
			name = (const struct vm_string *)vm_value_as_cell(list->names->elements[from + at]);
			style_probe_set(&probe, name);
			if (!style_probe_is(&probe, &expansion->longhands[at]))
				break;
			found[at] = from + at;
		}
		if (at == expansion->count)
			filled = at;
	}

	/* The first declaration of each longhand. */
	if (filled != expansion->count) {
		for (at = 0; at < expansion->count; at++)
			found[at] = UINT32_MAX;
		filled = 0;
		for (index = 0; index < list->names->length && filled < expansion->count; index++) {
			if (families != NULL && families[index] != family)
				continue;
			name = (const struct vm_string *)vm_value_as_cell(list->names->elements[index]);
			style_probe_set(&probe, name);
			slot = style_probe_member(expansion, &probe);
			if (slot < 0 || found[slot] != UINT32_MAX)
				continue;
			found[slot] = index;
			filled++;
		}
		if (filled != expansion->count)
			return;
	}

	/* None of them taken, and one priority. */
	first = found[0];
	last = found[0];
	for (at = 0; at < expansion->count; at++) {
		index = found[at];
		if (consumed != NULL && consumed[index])
			return;
		priority = vm_to_boolean(list->priorities->elements[index]) != 0;
		if (at != 0 && priority != *important)
			return;
		*important = priority;
		values[at] = (struct vm_string *)vm_value_as_cell(list->values->elements[index]);
		if (places != NULL)
			places[at] = index;
		if (index < first)
			first = index;
		if (index > last)
			last = index;
	}

	/* A shorthand of a value that stays whole, among them, sets them after the ones before it. */
	if (last - first + 1U != expansion->count) {
		for (index = first + 1U; index < last; index++) {
			name = (const struct vm_string *)vm_value_as_cell(list->names->elements[index]);
			other = style_expansion_of(name);
			if (other != NULL && style_expansion_overlaps(expansion, other))
				return;
		}
	}
	*complete = 1;
}

/* Reads a shorthand's value from its longhands (not present when they do not say one). */
static int
style_expansion_get(
	struct vm_realm *realm,
	const struct style_list *list,
	const struct vm_string *name,
	vm_value *result,
	int *present)
{
	const struct style_expansion *expansion;
	struct vm_string *values[STYLE_SPLIT_MAX];
	struct vm_string *text;
	struct wb_units joined;
	size_t start;
	int important;
	int complete;
	int omitted;
	int ok;
	int status;

	*present = 0;
	expansion = style_expansion_of(name);
	if (expansion == NULL)
		return 0;
	style_expansion_gather(list, expansion, NULL, NULL, UINT32_MAX, values, NULL, &important, &complete);
	if (!complete)
		return 0;

	/* The value, as a declaration the engine reads (the longhands may have values the shorthand does not take). */
	wb_units_init(&joined);
	status = style_append_ascii(&joined, expansion->name);
	if (status == 0)
		status = wb_units_append(&joined, style_colon_space, 2);
	start = joined.length;
	if (status == 0)
		status = style_expansion_make(realm, expansion, values, &joined, 0, &ok, &omitted);
	if (status == 0 && ok) {
		text = vm_string_from_units(realm->heap, joined.data + start, joined.length - start);
		if (text == NULL) {
			status = ENOMEM;
		} else {
			*result = vm_value_cell(text);
			*present = 1;
		}
	}
	wb_units_release(&joined);
	return status;
}

/* Tells whether a shorthand's longhands are all declared !important. */
static int
style_expansion_important(
	const struct style_list *list,
	const struct vm_string *name)
{
	const struct style_expansion *expansion;
	struct vm_string *values[STYLE_SPLIT_MAX];
	int important;
	int complete;

	expansion = style_expansion_of(name);
	if (expansion == NULL)
		return 0;
	style_expansion_gather(list, expansion, NULL, NULL, UINT32_MAX, values, NULL, &important, &complete);
	return complete && important;
}

/*
 * Appends a declaration, as its longhands when it is a shorthand that can
 * be split (the name and the value are kept alive by the caller).
 */
static int
style_list_append_declaration(
	struct vm_realm *realm,
	struct style_list *list,
	struct vm_string *name,
	struct vm_string *value,
	int important)
{
	const struct style_expansion *expansion;
	struct style_split split;
	unsigned at;
	int ok;
	int status;

	/* Any other property, or a value that stays whole, is one declaration. */
	expansion = style_expansion_of(name);
	if (expansion == NULL)
		return style_list_append(realm, list, name, value, important);
	status = style_split_make(realm, expansion, value, &split, &ok);
	if (status != 0)
		return status;
	if (!ok)
		return style_list_append(realm, list, name, value, important);

	/* Each longhand with the shorthand's priority. */
	for (at = 0; at < expansion->count && status == 0; at++)
		status = style_list_append(realm, list, style_split_name(&split, at), style_split_value(&split, at), important);
	style_split_release(realm, &split);
	return status;
}

/*
 * Makes room in declarations for a shorthand's: the declarations of its
 * own name go (but not when keep_own), and so do the smaller shorthands it
 * sets, and, when its value stays whole, its longhands.  *removed is 1 when
 * any went.
 */
static int
style_remove_covered(
	struct vm_realm *realm,
	struct style_list *list,
	const struct style_expansion *expansion,
	int longhands,
	int keep_own,
	int *removed)
{
	const struct vm_string *name;
	uint32_t index;
	uint8_t family;
	int status;

	family = style_expansion_family(expansion);
	index = 0;
	while (index < list->names->length) {
		name = (const struct vm_string *)vm_value_as_cell(list->names->elements[index]);

		/* The longhands and the smaller shorthands a shorthand covers are all of its family; only its own name may be of none. */
		if (style_name_family(name) != family && (keep_own || !vm_string_equal_ascii(name, expansion->name))) {
			index++;
			continue;
		}
		if ((vm_string_equal_ascii(name, expansion->name) && !keep_own) ||
		    style_expansion_covers(expansion, name) ||
		    (longhands && style_expansion_member(expansion, name) >= 0)) {
			status = style_list_remove_at(realm, list, index);
			if (status != 0)
				return status;
			*removed = 1;
		} else {
			index++;
		}
	}
	return 0;
}

/*
 * Sets a shorthand in declarations: its longhands take the values in
 * place (or are appended), as the longhands of a declaration read from
 * text do.  A value that stays whole is left to the caller (*whole) once
 * what it covers is gone.  *changed is 0 when the declarations are as
 * they were.  *place is a longhand that has taken a value in place when
 * no declaration went or was appended, and UINT32_MAX otherwise.
 */
static int
style_set_shorthand(
	struct vm_realm *realm,
	struct style_list *list,
	const struct style_expansion *expansion,
	int important,
	const struct vm_string *value,
	int *whole,
	int *changed,
	uint32_t *place)
{
	struct style_split split;
	struct vm_string *name;
	struct vm_string *part;
	unsigned at;
	uint32_t index;
	int moved;
	int ok;
	int status;

	/* The value's longhands. */
	*changed = 0;
	*whole = 0;
	*place = UINT32_MAX;
	status = style_split_make(realm, expansion, value, &split, &ok);
	if (status != 0)
		return status;

	/* A value that stays whole replaces what it covers. */
	if (!ok) {
		*whole = 1;
		return style_remove_covered(realm, list, expansion, 1, 1, changed);
	}

	/* A split one replaces the shorthand, and the smaller ones it covers. */
	moved = 0;
	status = style_remove_covered(realm, list, expansion, 0, 0, &moved);
	for (at = 0; at < expansion->count && status == 0; at++) {
		name = style_split_name(&split, at);
		part = style_split_value(&split, at);
		if (!style_find(list, name, &index)) {
			status = style_list_append(realm, list, name, part, important);
			moved = 1;
			continue;
		}
		if ((vm_to_boolean(list->priorities->elements[index]) != 0) == (important != 0) &&
		    vm_string_equal((const struct vm_string *)vm_value_as_cell(list->values->elements[index]), part))
			continue;
		list->values->elements[index] = vm_value_cell(part);
		vm_heap_barrier(realm->heap, &list->values->cell, part);
		list->priorities->elements[index] = vm_value_boolean(important);
		*changed = 1;
		*place = index;
	}
	style_split_release(realm, &split);

	/* Declarations that went or were appended leave no one place that has changed. */
	if (moved) {
		*changed = 1;
		*place = UINT32_MAX;
	}
	return status;
}

/*
 * Writes the declaration of a place of the list, or the shorthand the
 * longhand at it is part of with the other longhands of it (the ones it
 * puts together are marked in consumed).  *lossy is set to 1 when the
 * shorthand leaves out what its value does not say.
 */
static int
style_serialize_at(
	struct vm_realm *realm,
	const struct style_list *list,
	uint32_t index,
	uint8_t *consumed,
	const uint8_t *families,
	struct wb_units *units,
	int *grouped,
	int *lossy)
{
	static const uint16_t important[] = {' ', '!', 'i', 'm', 'p', 'o', 'r', 't', 'a', 'n', 't'};
	static const uint16_t semicolon = ';';
	static const uint16_t space = ' ';
	struct style_probe probe;
	const struct style_expansion *expansion;
	const struct vm_string *name;
	struct vm_string *values[STYLE_SPLIT_MAX];
	uint32_t places[STYLE_SPLIT_MAX];
	size_t row;
	size_t mark;
	size_t start;
	unsigned at;
	uint8_t family;
	int priority;
	int complete;
	int omitted;
	int ok;
	int status;

	/* Only a few names are longhands of a shorthand. */
	*grouped = 0;
	name = (const struct vm_string *)vm_value_as_cell(list->names->elements[index]);
	family = families[index];
	if (family == STYLE_FAMILY_NONE)
		return 0;

	/* The first shorthand that has this longhand and all its others. */
	style_probe_set(&probe, name);
	for (row = 0; row < STYLE_EXPANSION_COUNT; row++) {
		expansion = &style_expansions[row];
		if (style_expansion_family(expansion) != family || style_probe_member(expansion, &probe) < 0)
			continue;
		style_expansion_gather(list, expansion, consumed, families, index, values, places, &priority, &complete);
		if (!complete)
			continue;

		/* "name: value", after a space unless it is the first. */
		mark = units->length;
		status = 0;
		if (mark != 0)
			status = wb_units_append(units, &space, 1);
		start = units->length;
		if (status == 0)
			status = style_append_ascii(units, expansion->name);
		if (status == 0)
			status = wb_units_append(units, style_colon_space, 2);
		if (status == 0)
			status = style_expansion_make(realm, expansion, values, units, start, &ok, &omitted);
		if (status != 0)
			return status;

		/* One the engine does not read stays as its longhands. */
		if (!ok) {
			units->length = mark;
			continue;
		}

		/* The priority and the semicolon. */
		if (priority)
			status = wb_units_append(units, important, sizeof(important) / sizeof(important[0]));
		if (status == 0)
			status = wb_units_append(units, &semicolon, 1);
		if (status != 0)
			return status;

		/*
		 * A value that leaves out what the longhands say, or that gathers longhands out of their order, does not
		 * read back as they were.
		 */
		for (at = 0; at < expansion->count; at++) {
			consumed[places[at]] = 1;
			if (places[at] != places[0] + at)
				*lossy = 1;
		}
		if (omitted)
			*lossy = 1;
		*grouped = 1;
		return 0;
	}
	return 0;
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
	status = style_serialize(realm, &list, 1, &units, NULL, NULL, NULL);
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
	struct style_starts starts;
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
	int readback;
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
	status = style_write(realm, element, &kept, NULL, &starts, &written, &readback);
	if (status == 0 && clean && readback && element->inline_style_source == written)
		(void)style_cache_store(realm, element, &kept, vm_value_cell(written), 1, &starts);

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
			status = style_expansion_get(realm, &list, name, result, &present);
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
	if (present)
		important = vm_to_boolean(list.priorities->elements[index]);
	else
		important = style_expansion_important(&list, name);
	vm_heap_remove_root(realm->heap, &name_root);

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
		if (status == 0 && !present)
			status = style_expansion_get(realm, &list, name, result, &present);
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
