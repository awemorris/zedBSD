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
 * name (and "webkit" and "Webkit" ones for the -webkit- names), each made
 * when it is first read.  A value generally reads back as written, with its whitespace, a display value
 * and selected parsed values put in canonical form (the same whether a
 * setter, the attribute or cssText gives them).  A shorthand that has
 * longhands of its own (margin, border, outline, flex, grid,
 * text-decoration, place-*, border-radius, columns, list-style and the
 * like) is split into them when it is read, and the longhands are put
 * together again as the shorthand when they are written; any other
 * shorthand (font, background, transition and the like) is kept as it is
 * written.  A new declaration is made each time style is read.
 */

#include "bind/internal.h"
#include "base/thread.h"
#include "css/css.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest property name the accessors are made for, with its terminator. */
#define STYLE_NAME_MAX		64U

/* Room for every accessor of CSSStyleDeclaration's prototype (each property under its one to three names). */
#define STYLE_ACCESSOR_MAX	2048U

_Static_assert(BIND_LAZY_STYLE + STYLE_ACCESSOR_MAX <= BIND_LAZY_HANDLER, "the style accessors' numbers stay below the handlers'");

/* How an accessor's name is written from its property's. */
enum style_name_form {
	STYLE_NAME_CSS,
	STYLE_NAME_CAMEL,
	STYLE_NAME_WEBKIT,
	STYLE_NAME_FLOAT
};

/* One accessor of CSSStyleDeclaration's prototype: the property's CSS name and the form of the accessor's name. */
struct style_accessor_entry {
	const char *css;
	uint8_t form;
};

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
	STYLE_FAMILY_OVERSCROLL,
	STYLE_FAMILY_GAP,
	STYLE_FAMILY_FLEX,
	STYLE_FAMILY_DECORATION,
	STYLE_FAMILY_GRID,
	STYLE_FAMILY_ALIGN,
	STYLE_FAMILY_COLUMNS,
	STYLE_FAMILY_LIST,
	STYLE_FAMILY_POSITION_TRY,
	STYLE_FAMILY_OFFSET,
	STYLE_FAMILY_SCROLL_MARGIN,
	STYLE_FAMILY_SCROLL_PADDING,
	STYLE_FAMILY_COLUMN_RULE,
	STYLE_FAMILY_INTRINSIC,
	STYLE_FAMILY_EMPHASIS,
	STYLE_FAMILY_CONTAINER,
	STYLE_FAMILY_WRAP,
	STYLE_FAMILY_TEXT_BOX,
	STYLE_FAMILY_TIMELINE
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
 * The text an element's declarations were last written as (VM_VALUE_EMPTY
 * when it is not known), with the places of their parts (an array of the
 * numbers style_starts holds), and a declaration whose value or priority has
 * changed since (changed); any other that has changed is of its family.  The
 * function that has it as a variable pins the two values.
 */
struct style_previous {
	vm_value text;
	vm_value starts;
	uint32_t changed;
};

struct style_memo_entry {
	uint16_t length;
	uint8_t valid;
	uint8_t quirks;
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

/*
 * What a window remembers of how the style engine shares out a shorthand's
 * value: a direct-mapped table keyed by the shorthand and the value's
 * characters (a longer value is not remembered).  The longhands' values
 * are kept as style_join_key makes a key of them.
 */
#define STYLE_SPLIT_ENTRIES	64U
#define STYLE_SPLIT_KEY_UNITS	64U

struct style_split_entry {
	uint16_t key_length;
	uint8_t row;
	uint8_t result;
	uint16_t key[STYLE_SPLIT_KEY_UNITS];
	uint16_t text[STYLE_JOIN_KEY_UNITS];
};

struct style_memo {
	struct style_memo_entry entries[STYLE_MEMO_ENTRIES];
	struct style_join_entry joins[STYLE_JOIN_ENTRIES];
	struct style_split_entry splits[STYLE_SPLIT_ENTRIES];
};

/*
 * The declarations of a style attribute while one is read or written:
 * three arrays of the same length, the names (lower case, but a custom
 * property's as it is), the values (trimmed, without !important) and the
 * priorities (true for !important).  The function that has it as a variable
 * pins the three before they are given values, and those it is passed to
 * take an array out of its value anew after a call that may collect.
 */
struct style_list {
	vm_value names;
	vm_value values;
	vm_value priorities;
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
static int style_parent_rule(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_get_property_value(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_get_property_priority(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_word_important(const struct vm_string *priority);
static int style_declared(struct vm_realm *realm, struct dom_element *element, struct vm_string *name, vm_value *result);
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
	{ "parentRule", style_parent_rule, NULL },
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
static int style_element_quirks(const struct dom_element *element);
static int style_parse(struct vm_realm *realm, const uint16_t *units, size_t length, int quirks, struct style_list *list, int *clean);
static int style_cache_store(struct vm_realm *realm, struct dom_element *element, const struct style_list *list, vm_value key, int exact, const struct style_starts *starts);
static int style_round_trips(const struct vm_string *text, int name);
static int style_value_close(struct vm_realm *realm, struct vm_string *value, struct vm_string **out);
static int style_parse_one(struct vm_realm *realm, const uint16_t *units, size_t start, size_t end, int open, int quirks, struct style_list *list);
static int style_line_break(const uint16_t *units, size_t start, size_t end);
static int style_value_suspect(const uint16_t *units, size_t start, size_t end);
static int style_name_decode(const uint16_t *units, size_t start, size_t end, struct wb_units *out, int *ok);
static void style_trim(const uint16_t *units, size_t *start, size_t *end);
static void style_trim_comments(const uint16_t *units, size_t *start, size_t *end);
static int style_strip_important(const uint16_t *units, size_t start, size_t *end);
static int style_write(struct vm_realm *realm, struct dom_element *element, const struct style_list *list, const struct style_previous *previous, struct style_starts *starts, struct vm_string **written, int *readback);
static int style_serialize(struct vm_realm *realm, const struct style_list *list, int canonical, struct wb_units *units, int *lossy, const struct style_previous *previous, struct style_starts *starts);
static int style_append_previous(struct wb_units *units, const struct style_previous *previous, uint32_t first, uint32_t last, uint32_t *starts);
static uint8_t style_name_family(const struct vm_string *name);
static int style_serialize_at(struct vm_realm *realm, const struct style_list *list, uint32_t index, int canonical, uint8_t *consumed, const uint8_t *families, struct wb_units *units, int *grouped, int *lossy);
static int style_find(const struct style_list *list, const struct vm_string *name, uint32_t *index);
static int style_set(struct vm_realm *realm, struct dom_element *element, struct vm_string *name, struct vm_string *value, int important);
static int style_remove(struct vm_realm *realm, struct dom_element *element, struct vm_string *name, vm_value *old_value);
static int style_list_create(struct vm_realm *realm, struct style_list *list);
static int style_list_append(struct vm_realm *realm, struct style_list *list, struct vm_string *name, struct vm_string *value, int important);
static int style_list_remove_at(struct vm_realm *realm, struct style_list *list, uint32_t index);
static int style_list_collapse(struct vm_realm *realm, struct style_list *list);
struct style_whole;
static const struct style_whole *style_whole_of(const struct vm_string *name);
static int style_whole_covers(const struct vm_string *shorthand, const struct vm_string *name);
static int style_all_covers(const struct vm_string *name);
static int style_take_covered(struct vm_realm *realm, struct style_list *list, struct vm_string *name, int *changed);
static int style_valid(struct vm_realm *realm, const struct vm_string *name, const struct vm_string *value, int quirks, int *valid);
static int style_valid_text(struct vm_realm *realm, const uint16_t *text, size_t length, int quirks, int *valid);
static int style_canonical_quirks(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_border_image(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_gradient(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_value(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_opacity(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_legacy(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_misc(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_decoration_line(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_scroll_snap(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_units_is(const uint16_t *units, size_t length, const char *word);
static int style_canonical_filter(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_contain(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_shadow(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_shape(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_offset(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_color_url(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_case(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_size(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_grid_empty_lines(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_grid_auto_flow(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_grid_placement(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_flex(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_wide_keyword(const struct vm_string *value);
static int style_canonical_overflow(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_gutter(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_box_edge(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_comments(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_space(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_substitutes(const struct wb_units *source);
static int style_space_plain(const struct vm_string *value);
static int style_ident_unit(uint16_t unit);
static size_t style_component_end(const struct wb_units *source, size_t index);
static int style_canonical_display(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_anchor(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_canonical_timeline(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
struct style_expansion;
static const struct style_expansion *style_expansion_of(const struct vm_string *name);
static int style_expansion_member(const struct style_expansion *expansion, const struct vm_string *name);
static int style_expansion_get(struct vm_realm *realm, const struct style_list *list, const struct vm_string *name, vm_value *result, int *present);
static int style_expansion_important(const struct style_list *list, const struct vm_string *name);
static int style_canonical_whole(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_list_style_is_image(const uint16_t *units, size_t length);
static int style_canonical_list_style(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_whole_longhand(const struct vm_string *name);
static int style_engine_reads(struct vm_realm *realm, const struct vm_string *name, int *known);
static uint32_t style_whole_find(const struct style_list *list, const struct vm_string *name, uint32_t before);
static int style_whole_merge(struct vm_realm *realm, struct style_list *list, uint32_t index, const struct vm_string *name, const struct vm_string *value, int *merged, int *changed);
static int style_whole_gather(struct vm_realm *realm, struct style_list *list);
static int style_whole_taken(const struct style_list *list, uint32_t place, const struct vm_string *name, const char *longhand);
static int style_whole_break(struct vm_realm *realm, struct style_list *list, uint32_t index, const struct vm_string *name, int *broken);
static int style_animation_unwritable(const struct style_list *list, const struct vm_string *name);
static int style_whole_part(struct vm_realm *realm, const struct style_list *list, const struct vm_string *name, vm_value *result, int *present, int *important);
static int style_list_append_declaration(struct vm_realm *realm, struct style_list *list, struct vm_string *name, struct vm_string *value, int important);
static int style_remove_covered(struct vm_realm *realm, struct style_list *list, const struct style_expansion *expansion, int longhands, int keep_own, int *removed);
static int style_set_shorthand(struct vm_realm *realm, struct style_list *list, const struct style_expansion *expansion, int important, const struct vm_string *value, int *whole, int *changed, uint32_t *place);
static int style_property_name(struct vm_realm *realm, struct wb_units *units, struct vm_string **name);
static int style_standard_name(struct wb_units *name);
static int style_mask_standard(struct vm_realm *realm, struct vm_string **name, struct vm_string **value);
static int style_webkit_column_break_standard(struct vm_realm *realm, struct vm_string **name, struct vm_string **value, int *mapped);
static int style_name_settable(const struct vm_string *name);
static int style_accessor(struct vm_realm *realm, const char *name, struct vm_string *property, vm_value *value);
static int style_accessor_key(struct vm_heap *heap, void *context, uint32_t index, vm_value *key);
static void style_accessor_name(const struct style_accessor_entry *entry, char out[STYLE_NAME_MAX]);
static void style_accessors_make(void *argument);
static void style_accessors_add(const char *css);
static void style_accessor_add(const char *css, enum style_name_form form);
static int style_engine_knows(const char *name);
static void style_camel_case(const char *name, int capital, char out[STYLE_NAME_MAX]);
static int style_is_space(uint16_t unit);
static int style_member_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_member_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int style_number_maybe(const struct vm_string *name, const struct vm_string *value);
static int style_integer_name(const struct vm_string *name, const char *ascii);
static int style_zero_length_name(const struct vm_string *name, const char *ascii);
static int style_canonical_numbers(struct wb_units *units, size_t from, int integers, int zero_lengths);
static int style_name_starts(const struct vm_string *name, const char *prefix);
static int style_name_ends(const struct vm_string *name, const char *suffix);
static int style_canonical_factor(struct vm_realm *realm, const struct vm_string *name, struct vm_string *value, struct vm_string **out);
static int style_native_name(const struct vm_object *declaration, uint32_t index, vm_value *name, uint32_t *length);
static int style_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int style_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int style_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int style_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int style_prevent_extensions(struct vm_object *object, int *allowed);

/* The accessors of CSSStyleDeclaration's prototype, in the order they are on it; listed once for the process. */
static struct style_accessor_entry style_accessors[STYLE_ACCESSOR_MAX];
static uint32_t style_accessor_count;
static struct wb_once style_accessors_once = WB_ONCE_INIT;

/* The indexed properties of an element's declaration, which follow its style attribute. */
static const struct vm_native_operations style_native = {
	style_get_own,
	style_own_keys,
	style_define,
	style_delete,
	style_prevent_extensions, NULL, NULL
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

/*
 * Gives CSSStyleDeclaration's prototype an accessor for each property the
 * style engine knows, and for each one only the computed style lists: by its
 * CSS name, its camel-case name, and for a -webkit- name also the camel-case
 * name that starts with "Webkit"; and cssFloat for float.  Each is made when
 * it is first read (bind_style_lazy_make).  Makes the CSS namespace too.
 */
int
bind_style_install(
	struct bind_window *window)
{
	int status;

	/* The accessors, listed once and added at once. */
	wb_once_run(&style_accessors_once, style_accessors_make, NULL);
	status = vm_object_add_lazy_accessors(window->realm->heap, window->prototypes[BIND_CSS_STYLE_DECLARATION], window->realm, BIND_LAZY_STYLE, style_accessor_count,
	    style_accessor_key, NULL, VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return status;

	/* Succeeded: the prototype has the accessors. */
	return 0;
}

/*
 * Makes the accessor of CSSStyleDeclaration's prototype at an index of the
 * list (bind_style_install gave the prototype its name): the realm's maker
 * passes the index.  An index past the list makes none.
 */
int
bind_style_lazy_make(
	struct vm_realm *realm,
	uint32_t index,
	vm_value *value)
{
	const struct style_accessor_entry *entry;
	struct vm_string *property;
	uint16_t units[STYLE_NAME_MAX];
	char name[STYLE_NAME_MAX];
	const char *standard;
	size_t length;
	size_t at;
	int status;

	/* The list was made when the first prototype took its names. */
	*value = VM_VALUE_UNDEFINED;
	if (index >= style_accessor_count)
		return 0;
	entry = &style_accessors[index];
	style_accessor_name(entry, name);

	/* The property's name, which the functions keep: the standard one for an alias, float for cssFloat. */
	standard = entry->css;
	if (entry->form != STYLE_NAME_FLOAT) {
		length = strlen(entry->css);
		for (at = 0; at < length; at++)
			units[at] = (uint16_t)(unsigned char)entry->css[at];
		standard = css_property_standard_name(units, length);
		if (standard == NULL)
			standard = entry->css;
	}
	property = vm_atom_from_ascii(realm->heap, standard);
	if (property == NULL)
		return ENOMEM;

	/* The accessor. */
	status = style_accessor(realm, name, property, value);
	if (status != 0)
		return status;

	/* Succeeded: the accessor is made. */
	return 0;
}

/* Gives the key of the accessor at an index of the list. */
static int
style_accessor_key(
	struct vm_heap *heap,
	void *context,
	uint32_t index,
	vm_value *key)
{
	char name[STYLE_NAME_MAX];

	UNUSED_PARAMETER(context);

	/* The name in its form. */
	style_accessor_name(&style_accessors[index], name);
	*key = vm_key_from_ascii(heap, name);
	if (*key == VM_VALUE_EMPTY)
		return ENOMEM;

	/* Succeeded: the key. */
	return 0;
}

/* Writes an accessor's name in its form. */
static void
style_accessor_name(
	const struct style_accessor_entry *entry,
	char out[STYLE_NAME_MAX])
{
	/* The CSS name as it is, its camel-case form (with "Webkit" for that form), or cssFloat. */
	switch (entry->form) {
	case STYLE_NAME_CAMEL:
		style_camel_case(entry->css, 0, out);
		break;
	case STYLE_NAME_WEBKIT:
		style_camel_case(entry->css, 1, out);
		break;
	case STYLE_NAME_FLOAT:
		(void)snprintf(out, STYLE_NAME_MAX, "cssFloat");
		break;
	default:
		(void)snprintf(out, STYLE_NAME_MAX, "%s", entry->css);
		break;
	}
}

/* Lists the accessors (run once). */
static void
style_accessors_make(
	void *argument)
{
	const char *name;
	size_t index;

	UNUSED_PARAMETER(argument);

	/* Each name the engine knows. */
	for (index = 0;; index++) {
		name = css_property_name(index);
		if (name == NULL)
			break;
		style_accessors_add(name);
	}

	/* Each name only the computed style lists, unless the engine knows it too. */
	for (index = 0;; index++) {
		name = bind_computed_fallback_name(index);
		if (name == NULL)
			break;
		if (style_engine_knows(name))
			continue;
		style_accessors_add(name);
	}

	/* The shorthand of every property, which the parser expands and no table lists. */
	style_accessor_add("all", STYLE_NAME_CSS);

	/* The CSSOM alias of float. */
	style_accessor_add("float", STYLE_NAME_FLOAT);
}

/* Lists the accessors of one property: its CSS name, its camel-case name and, for -webkit-, its Webkit name. */
static void
style_accessors_add(
	const char *css)
{
	/* A name too long for the buffers is left out. */
	if (strlen(css) + 1U > STYLE_NAME_MAX)
		return;

	/* The CSS name, then the camel-case one. */
	style_accessor_add(css, STYLE_NAME_CSS);
	style_accessor_add(css, STYLE_NAME_CAMEL);

	/* A -webkit- name also has its "Webkit" form. */
	if (strncmp(css, "-webkit-", 8) == 0)
		style_accessor_add(css, STYLE_NAME_WEBKIT);
}

/* Lists one accessor. */
static void
style_accessor_add(
	const char *css,
	enum style_name_form form)
{
	/* The list has room for every name of the engine's tables. */
	assert(style_accessor_count < STYLE_ACCESSOR_MAX);
	style_accessors[style_accessor_count].css = css;
	style_accessors[style_accessor_count].form = (uint8_t)form;
	style_accessor_count++;
}

/*
 * Gives the CSSStyleDeclaration of an element's style attribute (style), the
 * same object each time: the element keeps it once made, and it keeps the
 * element's object.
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
	struct vm_object *prototype;
	struct dom_element *element;
	struct dom_node *node;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The element gives the same declaration every time. */
	element = (struct dom_element *)node;
	if (element->style_declaration != NULL) {
		*result = vm_value_newest(vm_value_cell(element->style_declaration));
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);

	/* The prototype of the realm of the element's document, whichever realm's getter reads first. */
	window = bind_window_of(realm);
	status = bind_interface_prototype(window, node->document, BIND_CSS_STYLE_DECLARATION, &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The declaration, which keeps the element's object. */
	declaration = vm_object_create(realm->heap, prototype);
	if (declaration == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	declaration->kind = VM_KIND_PLATFORM;
	declaration->internal = this_value;
	declaration->native_operations = &style_native;

	/* The element keeps it. */
	element->style_declaration = declaration;
	dom_node_barrier(node, declaration);

	/* Succeeded: the declaration. */
	*result = vm_value_cell(declaration);
	return vm_pin_return(realm->heap, mark, 0);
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
	vm_pin_local(realm->heap, &declaration);
	status = vm_native_run(realm, bind_style, this_value, args, count, &declaration);
	if (status != 0)
		return status;

	/* Succeeded: its text is set. */
	status = vm_native_run(realm, style_css_text_set, declaration, args, count, result);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Writes one property of an element's inline style, as its
 * style.setProperty(name, value) does, with no script run.  The window is
 * the one of the element's document, whose realm holds the strings.
 */
int
bind_element_style_put(
	struct bind_window *window,
	struct dom_element *element,
	const char *name,
	const char *value)
{
	struct vm_heap *heap;
	struct vm_string *made;
	vm_value held_name;
	vm_value held_value;
	size_t mark;
	int status;

	/* The name and the value as strings, both kept while the other is made. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &held_name);
	vm_pin_local(heap, &held_value);
	made = vm_string_from_latin1(heap, (const unsigned char *)name, strlen(name));
	if (made == NULL)
		return vm_pin_return(heap, mark, ENOMEM);
	vm_keep(&held_name, made);
	made = vm_string_from_latin1(heap, (const unsigned char *)value, strlen(value));
	if (made == NULL)
		return vm_pin_return(heap, mark, ENOMEM);
	vm_keep(&held_value, made);

	/* Sets the declaration (the strings may have moved since they were made). */
	status = style_set(window->realm, element, (struct vm_string *)(void *)vm_value_as_cell(held_name), (struct vm_string *)(void *)vm_value_as_cell(held_value), 0);
	return vm_pin_return(heap, mark, status);
}

/* Answers CSS.supports for a property and a value, or for a condition as @supports takes it. */
int
bind_css_supports(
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
	int valid;
	int status;

	UNUSED_PARAMETER(this_value);
	valid = 0;
	if (count >= 2U) {
		/* The two-argument form uses the engine's actual declaration grammar. */
		wb_units_init(&units);
		status = bind_value_to_units(realm, args[0], &units);
		if (status == 0)
			status = style_property_name(realm, &units, &name);
		wb_units_release(&units);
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
		status = style_valid(realm, name, value, 0, &valid);
		vm_heap_remove_root(realm->heap, &name_root);
		if (status != 0)
			return status;
	} else {
		/* The one-argument form is a condition: groups joined by and, or and not, or a bare declaration. */
		status = bind_to_string(realm, count > 0U ? args[0] : VM_VALUE_UNDEFINED, &condition);
		if (status != 0)
			return status;
		wb_units_init(&units);
		status = vm_string_append_units(condition, &units);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
		status = css_supports_condition(realm->heap, units.data, units.length, &valid);
		wb_units_release(&units);
		if (status != 0)
			return status;
	}

	/* Unsupported declarations and conditions are false. */
	*result = vm_value_boolean(valid);
	return 0;
}

/* Answers CSS.escape: an identifier written as CSSOM serializes one. */
int
bind_css_escape(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *name;
	struct wb_units units;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The identifier is required. */
	if (count == 0U) {
		status = vm_throw_type_error(realm, "Failed to execute 'escape' on 'CSS': 1 argument required, but only 0 present.");
		return status;
	}

	/* The identifier as a string. */
	status = bind_to_string(realm, args[0], &name);
	if (status != 0)
		return status;

	/* Its serialization, collected apart and then made a string. */
	wb_units_init(&units);
	status = css_serialize_ident(name, &units);
	if (status == 0)
		status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the escaped identifier. */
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
	object = vm_object_of(this_value);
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
 * from.  The caller has pinned the list's three values.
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
	if (cache != NULL)
		cache = vm_object_now(cache);
	if (cache != NULL && vm_same_object(vm_object_elements(cache)[0], from)) {
		list->names = vm_object_elements(cache)[1];
		list->values = vm_object_elements(cache)[2];
		list->priorities = vm_object_elements(cache)[3];
		if (exact != NULL)
			*exact = vm_to_boolean(vm_object_elements(cache)[4]);

		/* The one who changes them writes them back (or leaves the element with nothing kept). */
		if (change)
			vm_object_elements(cache)[0] = VM_VALUE_UNDEFINED;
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
			status = style_parse(realm, units.data, units.length, style_element_quirks(element), list, &clean);
		wb_units_release(&units);
		if (status != 0)
			return status;
	}
	if (exact != NULL)
		*exact = clean;

	/* A reader shares them with the later readers (an element with no source has nothing worth keeping). */
	if (!change && source != NULL) {
		status = style_cache_store(realm, element, list, from, clean, NULL);
		if (status != 0)
			return status;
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
	vm_value cache;
	vm_value places;
	struct vm_cell *root;
	uint32_t count;
	uint32_t at;
	int32_t index;
	int present;
	int keep;
	struct vm_object *made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &cache);
	cache = VM_VALUE_EMPTY;
	vm_pin_argument(realm->heap, &key);
	vm_pin_local(realm->heap, &places);
	places = VM_VALUE_EMPTY;

	/* The element's array, made the first time. */
	cache = vm_value_cell(element->inline_style_cache);
	if (cache == VM_VALUE_EMPTY) {
		vm_heap_pretenure_begin(realm->heap);
		status = bind_array_create(realm, &made);
		if (status == 0)
			cache = vm_value_cell(made);
		vm_heap_pretenure_end(realm->heap);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		root = vm_value_as_cell(cache);
		status = vm_heap_add_root(realm->heap, &root);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		for (index = 0; index < 7 && status == 0; index++)
			status = vm_object_define(realm->heap, vm_object_of(cache), vm_value_int32(index), VM_VALUE_UNDEFINED, VM_PROPERTY_DEFAULT);
		vm_heap_remove_root(realm->heap, &root);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		cache = vm_value_cell(vm_object_now(vm_object_of(cache)));
		element->inline_style_cache = vm_object_of(cache);
		dom_node_barrier(&element->node, vm_object_of(cache));
	}
	cache = vm_value_cell(vm_object_now(vm_object_of(cache)));

	/* Forgets the places kept for an earlier text; they are kept again below when this one has them. */
	vm_object_elements(vm_object_of(cache))[6] = VM_VALUE_UNDEFINED;
	places = VM_VALUE_EMPTY;
	keep = 0;
	if (starts != NULL && starts->kept) {
		keep = vm_value_is_cell(key);
	}

	/* Finds or makes the array that holds the places of the parts (it stays with the element from one writing to the next). */
	status = 0;
	count = vm_object_of(list->names)->length + 1U;
	if (keep) {
		present = vm_value_is_object(vm_object_elements(vm_object_of(cache))[5]);
		if (present) {
			places = vm_value_cell(vm_object_of(vm_object_elements(vm_object_of(cache))[5]));
		} else {
			status = bind_array_create(realm, &made);
			if (status == 0)
				places = vm_value_cell(made);
			if (status == 0) {
				vm_object_elements(vm_object_now(vm_object_of(cache)))[5] = places;
				vm_heap_barrier(realm->heap, &vm_object_now(vm_object_of(cache))->cell, vm_object_of(places));
			}
		}
	}

	/* Gives the array a number for every place (the numbers are set below, after the last allocation). */
	while (keep && status == 0 && vm_object_of(places)->length < count) {
		status = vm_object_define(realm->heap, vm_object_of(places), vm_value_int32((int32_t)vm_object_now(vm_object_of(places))->length), vm_value_int32(0), VM_PROPERTY_DEFAULT);
		places = vm_value_cell(vm_object_now(vm_object_of(places)));
	}

	/* Keeps no places when they could not be made (the declarations are kept all the same). */
	if (status != 0)
		places = VM_VALUE_EMPTY;

	/* Stores the places of the parts. */
	for (at = 0; places != VM_VALUE_EMPTY && at < count; at++)
		vm_object_elements(vm_object_now(vm_object_of(places)))[at] = vm_value_int32((int32_t)starts->at[at]);

	/* Succeeded: the declarations and the source they stand for (stored with no allocation before the barrier). */
	vm_object_elements(vm_object_now(vm_object_of(cache)))[1] = list->names;
	vm_object_elements(vm_object_now(vm_object_of(cache)))[2] = list->values;
	vm_object_elements(vm_object_now(vm_object_of(cache)))[3] = list->priorities;
	vm_object_elements(vm_object_now(vm_object_of(cache)))[4] = vm_value_boolean(exact);
	if (places != VM_VALUE_EMPTY)
		vm_object_elements(vm_object_now(vm_object_of(cache)))[6] = key;
	vm_object_elements(vm_object_now(vm_object_of(cache)))[0] = key;
	vm_heap_barrier_owner(realm->heap, &vm_object_now(vm_object_of(cache))->cell);
	return vm_pin_return(realm->heap, mark, 0);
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
		*out = vm_string_fixed_units(realm->heap, units.data + start, units.length - start);
		if (*out == NULL)
			status = ENOMEM;
		else if ((*out)->length != 0U && !style_round_trips(*out, 0))
			*out = NULL;
	}
	wb_units_release(&units);
	return status;
}

/* Tells whether an element's inline style declarations are parsed in quirks mode. */
static int
style_element_quirks(
	const struct dom_element *element)
{
	/* SVG and MathML inline style attributes accept unitless lengths and hashless colors. */
	if (element->ns == DOM_NS_SVG || element->ns == DOM_NS_MATHML)
		return 1;

	/* The others follow their document. */
	if (element->node.document != NULL && element->node.document->quirks == DOM_QUIRKS)
		return 1;

	/* A document in standards mode. */
	return 0;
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
	int quirks,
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
			status = style_parse_one(realm, units, start, at, 0, quirks, list);
			if (status != 0)
				return status;
			start = at + 1U;
		}
	}

	/* The last one up to the end, maybe cut in the open (a backslash at the end would escape what is written after it). */
	*clean = scan.quote == 0 && !scan.comment && scan.depth == 0 && !stray;
	status = style_parse_one(realm, units, start, length, !*clean, quirks, list);
	if (status != 0)
		return status;

	/* Each property once, as the style sheet parser keeps it, and in its shorthand's value when that is kept whole. */
	status = style_list_collapse(realm, list);
	if (status == 0)
		status = style_whole_gather(realm, list);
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
	int quirks,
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
	    lower.data[1] == '-') {
		custom = 1;
		style_trim_comments(units, &value_start, &end);
	}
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
	value = vm_string_fixed_units(realm->heap, units + value_start, end - value_start);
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
		status = style_valid(realm, name, value, quirks, &valid);
	if (status == 0 && valid && quirks) {
		status = style_canonical_quirks(realm, name, value, &value);
		if (status == 0)
			value_root = &value->cell;
	}
	if (status == 0 && valid)
		status = style_mask_standard(realm, &name, &value);
	if (status == 0 && valid)
		status = style_webkit_column_break_standard(realm, &name, &value, NULL);
	if (status == 0 && valid) {
		name_root = &name->cell;
		value_root = &value->cell;
		status = style_list_append_declaration(realm, list, name, value, important);
	}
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

/* Moves *start past leading and *end before trailing whitespace and CSS comments. */
static void
style_trim_comments(
	const uint16_t *units,
	size_t *start,
	size_t *end)
{
	struct style_scan scan;
	size_t at;
	size_t step;
	size_t first;
	size_t last;
	int was_comment;
	int plain;

	/* Scans forward so strings, escapes and unquoted URLs are never mistaken for comments. */
	memset(&scan, 0, sizeof(scan));
	first = *end;
	last = *start;
	for (at = *start; at < *end; at += step) {
		was_comment = scan.comment;
		step = style_scan_step(&scan, units[at], at + 1U < *end ? (int32_t)units[at + 1U] : -1, &plain);
		if (was_comment || scan.comment)
			continue;
		if (plain && style_is_space(units[at]))
			continue;
		if (first == *end)
			first = at;
		last = at + step;
	}
	if (first == *end) {
		*end = *start;
		return;
	}
	*start = first;
	*end = last;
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
	for (index = 0; index < vm_object_of(list->names)->length && !factors; index++)
		factors = style_number_maybe((const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index]),
		    (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->values))[index]));
	if (factors) {
		status = style_serialize(realm, list, 1, &visible, NULL, NULL, NULL);
		if (status != 0)
			goto cleanup;
	}

	/* Both strings are made fixed in the old cells, where the element keeps them by their addresses. */
	source = vm_string_fixed_units(realm->heap, raw.data, raw.length);
	if (source == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The exact source survives the following serialized-string allocation. */
	roots[0] = &source->cell;
	text = source;
	if (factors)
		text = vm_string_fixed_units(realm->heap, visible.data, visible.length);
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
	const struct vm_object *places_kept;
	const struct vm_string *text;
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
	count = vm_object_of(list->names)->length;
	keep = 0;
	if (starts != NULL && count <= STYLE_STARTS_ROOM)
		keep = 1;
	if (starts != NULL)
		starts->kept = keep;

	/* Drops the earlier text unless its places were kept for as many declarations as there are now. */
	if (previous != NULL) {
		usable = 1;
		places_kept = vm_object_of(previous->starts);
		text = (const struct vm_string *)vm_value_as_cell(previous->text);
		if (previous->changed >= count)
			usable = 0;
		else if (places_kept->length <= count)
			usable = 0;
		else if (!vm_value_is_int32(vm_object_elements(places_kept)[count]))
			usable = 0;
		else if ((uint32_t)vm_value_as_int32(vm_object_elements(places_kept)[count]) != text->length)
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
	if (vm_object_of(list->names)->length > STYLE_CONSUMED_ROOM) {
		spare = (uint8_t *)malloc((size_t)vm_object_of(list->names)->length * 2U);
		if (spare == NULL)
			return ENOMEM;
		consumed = spare;
	}
	families = consumed + vm_object_of(list->names)->length;
	memset(consumed, 0, vm_object_of(list->names)->length);
	for (index = 0; index < vm_object_of(list->names)->length; index++)
		families[index] = style_name_family((const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index]));

	/* Writes each declaration, taking the ones that cannot have changed from the earlier text. */
	family = STYLE_FAMILY_NONE;
	if (previous != NULL)
		family = families[previous->changed];
	status = 0;
	for (index = 0; index < vm_object_of(list->names)->length && status == 0; index++) {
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

		/* Fixes the declaration strings before any canonical view is built. */
		name = vm_string_fix(realm->heap, vm_object_elements(vm_object_of(list->names))[index]);
		if (name == NULL) {
			status = ENOMEM;
			break;
		}
		value = vm_string_fix(realm->heap, vm_object_elements(vm_object_of(list->values))[index]);
		if (value == NULL) {
			status = ENOMEM;
			break;
		}
		priority = vm_to_boolean(vm_object_elements(vm_object_of(list->priorities))[index]);

		/* Longhands of a shorthand are written together. */
		status = style_serialize_at(realm, list, index, canonical, consumed, families, units, &grouped, lossy);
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
	const struct vm_object *places;
	const struct vm_string *text;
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

	/* The places and the earlier text (nothing here collects, so the two stay where they are). */
	places = vm_object_of(previous->starts);
	text = (const struct vm_string *)vm_value_as_cell(previous->text);

	/* Finds the parts in the earlier text. */
	start = (uint32_t)vm_value_as_int32(vm_object_elements(places)[first]);
	end = (uint32_t)vm_value_as_int32(vm_object_elements(places)[last]);
	if (end > text->length)
		return EINVAL;
	if (start > end)
		return EINVAL;

	/* Reads the earlier text as it is stored. */
	wide = NULL;
	narrow = NULL;
	if ((text->flags & VM_STRING_WIDE) != 0)
		wide = vm_string_units(text);
	else
		narrow = vm_string_latin1(text);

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
			place = (uint32_t)vm_value_as_int32(vm_object_elements(places)[at]);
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
	for (at = 0; at < vm_object_of(list->names)->length; at++) {
		other = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[at]);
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
	struct vm_object *cache;
	struct vm_string *written;
	vm_value held_name;
	vm_value held_value;
	vm_value kept_text;
	vm_value kept_starts;
	size_t mark;
	uint32_t index;
	uint32_t later;
	uint32_t length;
	uint32_t place;
	vm_value key;
	int present;
	int read_exact;
	int exact;
	int untouched;
	int kept;
	int valid;
	int quirks;
	int whole;
	int merged;
	int changed;
	int readback;
	int status;

	/* The declarations, and the text they were last written as with its places, are read after calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &list.names);
	vm_pin_local(realm->heap, &list.values);
	vm_pin_local(realm->heap, &list.priorities);
	vm_pin_local(realm->heap, &previous.text);
	vm_pin_local(realm->heap, &previous.starts);
	vm_pin_local(realm->heap, &kept_text);
	vm_pin_local(realm->heap, &kept_starts);

	/* Caller strings survive validation, list creation and attribute publication. */
	vm_pin_local(realm->heap, &held_name);
	vm_pin_local(realm->heap, &held_value);
	vm_keep(&held_name, name);
	vm_keep(&held_value, value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &key);

	/* A value that is not one declaration's, or that the engine does not read, changes nothing. */
	quirks = style_element_quirks(element);
	status = style_value_close(realm, value, &value);
	if (status != 0 || value == NULL)
		goto cleanup;
	vm_keep(&held_value, value);
	status = style_valid(realm, name, value, quirks, &valid);
	if (status != 0)
		goto cleanup;
	if (!valid)
		goto cleanup;
	if (quirks) {
		status = style_canonical_quirks(realm, name, value, &value);
		if (status != 0)
			goto cleanup;
		vm_keep(&held_value, value);
	}
	status = style_mask_standard(realm, &name, &value);
	if (status != 0)
		goto cleanup;
	vm_keep(&held_name, name);
	vm_keep(&held_value, value);
	status = style_canonical_space(realm, name, value, &value);
	if (status != 0)
		goto cleanup;
	vm_keep(&held_value, value);
	status = style_canonical_comments(realm, name, value, &value);
	if (status != 0)
		goto cleanup;
	vm_keep(&held_value, value);
	status = style_webkit_column_break_standard(realm, &name, &value, NULL);
	if (status != 0)
		goto cleanup;
	vm_keep(&held_name, name);
	vm_keep(&held_value, value);

	/* A value of whitespace or comments alone is empty, which only a custom property's can be. */
	if (value->length == 0U && !style_name_starts(name, "--"))
		goto cleanup;
	status = style_canonical_value(realm, name, value, &value);
	if (status != 0)
		goto cleanup;
	vm_keep(&held_value, value);

	/* The declarations as they are, and whether they read back as they are written (the name and the value do). */
	status = style_read(realm, element, &list, 1, &read_exact, &key);
	if (status != 0)
		goto cleanup;
	length = vm_object_of(list.names)->length;
	exact = read_exact;

	/*
	 * Finds the text these very declarations were last written as, which
	 * the element keeps with the places of their parts when it can.
	 */
	previous.text = VM_VALUE_EMPTY;
	kept_text = VM_VALUE_EMPTY;
	kept_starts = VM_VALUE_EMPTY;
	cache = element->inline_style_cache;
	if (cache != NULL)
		cache = vm_object_now(cache);
	kept = 0;
	if (key != VM_VALUE_NULL && cache != NULL) {
		if (!vm_same_object(vm_object_elements(cache)[6], key))
			kept = 0;
		else if (!vm_same_object(vm_object_elements(cache)[1], list.names))
			kept = 0;
		else
			kept = vm_value_is_object(vm_object_elements(cache)[5]);
	}
	if (kept) {
		kept_text = key;
		kept_starts = vm_object_elements(cache)[5];
	}

	/* Tells whether the declaration set is the only thing that changes (the other changes are written whole). */
	untouched = 1;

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
			if (untouched && kept_text != VM_VALUE_EMPTY) {
				previous.text = kept_text;
				previous.starts = kept_starts;
				previous.changed = place;
			}
			goto write;
		}
		if (changed)
			length = UINT32_MAX;
	}

	/* A shorthand that stays whole (all is one) takes the place of what it covers. */
	if (expansion == NULL && (style_whole_of(name) != NULL || vm_string_equal_ascii(name, "all"))) {
		status = style_take_covered(realm, &list, name, &changed);
		if (status != 0)
			goto cleanup;
		if (changed) {
			length = UINT32_MAX;
			untouched = 0;
		}
	}

	/*
	 * A longhand a shorthand kept whole declares takes its place in the
	 * shorthand's value; when one of a higher priority declares it, that
	 * gives way to its other longhands.
	 */
	if (expansion == NULL && style_whole_longhand(name) && !style_find(&list, name, &index)) {
		place = style_whole_find(&list, name, vm_object_of(list.names)->length);
		changed = 0;
		if (place != vm_object_of(list.names)->length) {
			present = vm_to_boolean(vm_object_elements(vm_object_of(list.priorities))[place]) != 0;
			if (present == (important != 0)) {
				status = style_whole_merge(realm, &list, place, name, value, &merged, &changed);
				if (status == 0 && merged && changed)
					goto write;

				/* A shorthand that says it already changes nothing (the element keeps the list as read). */
				if (status == 0 && merged) {
					if (key != VM_VALUE_NULL)
						(void)style_cache_store(realm, element, &list, key, read_exact, NULL);
					goto cleanup;
				}
				changed = 0;
			} else if (present) {
				status = style_whole_break(realm, &list, place, name, &changed);
			}
			if (status != 0)
				goto cleanup;
		}
		if (changed) {
			length = UINT32_MAX;
			untouched = 0;
		}
	}

	/* The only declaration of it with the same value and priority changes nothing (the element keeps it as read). */
	present = style_find(&list, name, &index);
	if (present && vm_object_of(list.names)->length == length &&
	    (vm_to_boolean(vm_object_elements(vm_object_of(list.priorities))[index]) != 0) == (important != 0) &&
	    vm_string_equal((const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list.values))[index]), value)) {
		for (later = index + 1U; later < length; later++) {
			if (vm_string_equal((const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list.names))[later]), name))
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
		vm_write(realm->heap, vm_object_of(list.values), &vm_object_elements(vm_object_of(list.values))[index], vm_value_cell(value));
		vm_write(realm->heap, vm_object_of(list.priorities), &vm_object_elements(vm_object_of(list.priorities))[index], vm_value_boolean(important));
		later = index + 1U;
		while (later < vm_object_of(list.names)->length) {
			present = vm_string_equal((const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list.names))[later]), name);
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
		if (untouched && kept_text != VM_VALUE_EMPTY) {
			previous.text = kept_text;
			previous.starts = kept_starts;
			previous.changed = index;
		}
	}

write:
	/* The property the lines of BROWSER_WATCH name for this change of the attribute. */
	dom_changes_watch_style(element, name);

	/* Succeeded: the attribute holds the declarations, which the element keeps unless another change came in between. */
	earlier = NULL;
	if (previous.text != VM_VALUE_EMPTY)
		earlier = &previous;
	status = style_write(realm, element, &list, earlier, &starts, &written, &readback);
	if (status == 0 && exact && readback && element->inline_style_source == written)
		(void)style_cache_store(realm, element, &list, vm_value_cell(written), 1, &starts);

cleanup:
	/* The list and the inputs are let go after every validation or mutation outcome. */
	vm_pin_leave(realm->heap, mark);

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
	struct vm_string *value;
	struct vm_string *written;
	const struct vm_string *other;
	uint32_t index;
	vm_value held_name;
	vm_value held_old;
	vm_value key;
	vm_value joined;
	size_t mark;
	int present;
	int found;
	int valid;
	int removed;
	int legacy_break;
	int exact;
	int readback;
	int status;

	/* A -webkit- mask longhand's declarations are under the standard name. */
	status = style_mask_standard(realm, &name, NULL);
	if (status != 0)
		return status;
	legacy_break = 0;
	status = style_webkit_column_break_standard(realm, &name, NULL, &legacy_break);
	if (status != 0)
		return status;

	/* The requested property and the last removed value remain live until the mutation returns, and so does the list. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &list.names);
	vm_pin_local(realm->heap, &list.values);
	vm_pin_local(realm->heap, &list.priorities);
	vm_pin_local(realm->heap, &held_old);
	vm_pin_local(realm->heap, &held_name);
	vm_keep(&held_name, name);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &joined);
	vm_pin_local(realm->heap, &key);

	/* The declarations as they are. */
	status = style_read(realm, element, &list, 1, &exact, &key);
	if (status != 0)
		goto cleanup;

	/* The value of a property that has none. */
	status = bind_string(realm, "", &held_old);
	if (status != 0)
		goto cleanup;
	removed = 0;

	/* A shorthand goes with its longhands, and reports the value they make together. */
	expansion = style_expansion_of(name);
	if (expansion != NULL) {
		status = style_expansion_get(realm, &list, name, &joined, &present);
		if (status != 0)
			goto cleanup;
		if (present)
			held_old = joined;
		status = style_remove_covered(realm, &list, expansion, 1, 1, &removed);
		if (status != 0)
			goto cleanup;
	}

	/* A shorthand kept whole goes with the declarations of the properties it sets. */
	index = 0;
	while (expansion == NULL && style_whole_of(name) != NULL && index < vm_object_of(list.names)->length) {
		other = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list.names))[index]);
		if (!style_whole_covers(name, other)) {
			index++;
			continue;
		}
		status = style_list_remove_at(realm, &list, index);
		if (status != 0)
			goto cleanup;
		removed = 1;
	}

	/* Each declaration of the property, the last one's value reported. */
	for (;;) {
		present = style_find(&list, name, &index);
		if (!present)
			break;
		/* The returned old value uses the same canonical view as its getter. */
		if (!legacy_break) {
			value = vm_string_fix(realm->heap, vm_object_elements(vm_object_of(list.values))[index]);
			if (value == NULL) {
				status = ENOMEM;
				goto cleanup;
			}
			status = style_canonical_factor(realm, name, value, &value);
			if (status != 0)
				goto cleanup;
			held_old = vm_value_cell(value);
		}
		status = style_list_remove_at(realm, &list, index);
		if (status != 0)
			goto cleanup;
		removed = 1;
	}

	/* A longhand goes out of the shorthand kept whole that declares it, which gives way to its other longhands. */
	if (expansion == NULL && style_whole_longhand(name)) {
		status = style_whole_part(realm, &list, name, &joined, &present, &found);
		if (status != 0)
			goto cleanup;
		if (present && !removed)
			held_old = joined;
		for (index = vm_object_of(list.names)->length; index > 0U; index--) {
			other = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list.names))[index - 1U]);
			if (style_whole_of(other) == NULL || !style_whole_covers(other, name))
				continue;
			status = style_engine_reads(realm, name, &valid);
			if (status == 0 && valid)
				status = style_whole_break(realm, &list, index - 1U, name, &found);
			if (status != 0)
				goto cleanup;
			if (valid && found)
				removed = 1;
		}
	}

	/* Nothing removed leaves the attribute as it is, and the declarations what the element keeps. */
	if (!removed) {
		if (key != VM_VALUE_NULL)
			(void)style_cache_store(realm, element, &list, key, exact, NULL);
		goto cleanup;
	}

	/* The property the lines of BROWSER_WATCH name for this change of the attribute. */
	dom_changes_watch_style(element, name);

	/* Succeeded: the attribute holds the rest, which the element keeps unless another change came in between. */
	status = style_write(realm, element, &list, NULL, &starts, &written, &readback);
	if (status == 0 && exact && readback && element->inline_style_source == written)
		(void)style_cache_store(realm, element, &list, vm_value_cell(written), 1, &starts);

cleanup:
	/* The caller receives the value before it and the transient list are let go. */
	if (status == 0)
		*old_value = held_old;
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;
	return 0;
}

/* Makes three empty arrays for declarations, in the values of a list its owner has pinned. */
static int
style_list_create(
	struct vm_realm *realm,
	struct style_list *list)
{
	struct vm_object *made;
	int status;

	/* The names, in the list's own value before the next array is made. */
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	list->names = vm_value_cell(made);

	/* The values. */
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	list->values = vm_value_cell(made);

	/* Succeeded: and the priorities. */
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	list->priorities = vm_value_cell(made);
	return 0;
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
	vm_value held_name;
	vm_value held_value;
	vm_value priority;
	vm_value at;
	size_t mark;
	int status;

	/* Keep both new strings live until their arrays own them. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &held_name);
	vm_pin_local(realm->heap, &held_value);
	vm_keep(&held_name, name);
	vm_keep(&held_value, value);

	/* The value in the form a declaration keeps it. */
	status = style_canonical_space(realm, name, value, &value);
	if (status != 0)
		goto cleanup;
	vm_keep(&held_value, value);
	status = style_canonical_display(realm, name, value, &value);
	if (status != 0)
		goto cleanup;
	vm_keep(&held_value, value);
	status = style_canonical_decoration_line(realm, name, value, &value);
	if (status != 0)
		goto cleanup;
	vm_keep(&held_value, value);

	/* The place after the last. */
	at = vm_value_int32((int32_t)vm_object_of(list->names)->length);

	/* The name. */
	status = vm_property_put_own(realm->heap, &list->names, at, &held_name, VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* The value. */
	status = vm_property_put_own(realm->heap, &list->values, at, &held_value, VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* Succeeded: and the priority. */
	priority = vm_value_boolean(important);
	status = vm_property_put_own(realm->heap, &list->priorities, at, &priority, VM_PROPERTY_DEFAULT);

cleanup:
	/* The list now owns any installed string on both success and partial failure. */
	vm_pin_leave(realm->heap, mark);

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
	struct vm_object *names;
	struct vm_object *values;
	struct vm_object *priorities;
	uint32_t at;
	uint32_t length;
	int status;

	/* The arrays, which stay where they are until one is shortened. */
	names = vm_object_of(list->names);
	values = vm_object_of(list->values);
	priorities = vm_object_of(list->priorities);

	/* Each later declaration one place down. */
	length = names->length;
	for (at = index; at + 1U < length; at++) {
		vm_object_elements(names)[at] = vm_object_elements(names)[at + 1U];
		vm_object_elements(values)[at] = vm_object_elements(values)[at + 1U];
		vm_object_elements(priorities)[at] = vm_object_elements(priorities)[at + 1U];
	}

	/* The collector is told of the ones that moved. */
	vm_write_range(realm->heap, names, vm_object_elements(names) + index, length - index);
	vm_write_range(realm->heap, values, vm_object_elements(values) + index, length - index);
	vm_write_range(realm->heap, priorities, vm_object_elements(priorities) + index, length - index);

	/* The names are one shorter. */
	status = vm_array_set_length(realm->heap, vm_object_of(list->names), length - 1U);
	if (status != 0)
		return status;

	/* The values. */
	status = vm_array_set_length(realm->heap, vm_object_of(list->values), length - 1U);
	if (status != 0)
		return status;

	/* Succeeded: and the priorities. */
	status = vm_array_set_length(realm->heap, vm_object_of(list->priorities), length - 1U);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Keeps one declaration of each property, as the style sheet parser does:
 * an !important one wins over the others and then the last one wins (a
 * shorthand kept whole sets each property it covers).  The ones kept stay
 * in their order, but the !important ones go after the rest.
 */
static int
style_list_collapse(
	struct vm_realm *realm,
	struct style_list *list)
{
	struct vm_object *names;
	struct vm_object *values;
	struct vm_object *priorities;
	const struct vm_string *name;
	const struct vm_string *other_name;
	vm_value *kept;
	uint8_t *whole;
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

	/* The arrays, which stay where they are until one is shortened. */
	names = vm_object_of(list->names);
	values = vm_object_of(list->values);
	priorities = vm_object_of(list->priorities);

	/* One declaration has nothing to win over. */
	length = names->length;
	if (length < 2U)
		return 0;

	/* The kept names, values and priorities, each a third of one buffer. */
	kept = calloc((size_t)length * 3U, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;

	/* The declarations that are shorthands kept whole (none in most lists). */
	whole = calloc(length, 1);
	if (whole == NULL) {
		free(kept);
		return ENOMEM;
	}
	count = 0;
	for (index = 0; index < length; index++) {
		name = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_now(names))[index]);
		whole[index] = style_whole_of(name) != NULL || style_expansion_of(name) != NULL || vm_string_equal_ascii(name, "all");
		count += whole[index];
	}
	if (count == 0) {
		free(whole);
		whole = NULL;
	}

	/* The winners that are not !important, then the !important ones. */
	count = 0;
	for (pass = 0; pass < 2; pass++) {
		for (index = 0; index < length; index++) {
			important = vm_to_boolean(vm_object_elements(vm_object_now(priorities))[index]) != 0;
			if (important != pass)
				continue;

			/* A declaration of the same property (or a shorthand that covers it) with a higher priority, or a later one with the same, beats it. */
			name = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_now(names))[index]);
			beaten = 0;
			for (other = 0; other < length && !beaten; other++) {
				other_name = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_now(names))[other]);
				same = vm_string_equal(other_name, name);
				if (!same && whole != NULL && whole[other])
					same = style_whole_covers(other_name, name);
				if (!same || other == index)
					continue;
				other_important = vm_to_boolean(vm_object_elements(vm_object_now(priorities))[other]) != 0;
				if (other_important > important)
					beaten = 1;
				else if (other_important == important && other > index)
					beaten = 1;
			}
			if (beaten)
				continue;

			/* The winner. */
			kept[count] = vm_object_elements(vm_object_now(names))[index];
			kept[length + count] = vm_object_elements(vm_object_now(values))[index];
			kept[length * 2U + count] = vm_object_elements(vm_object_now(priorities))[index];
			count++;
		}
	}

	/* The winners in place of the declarations (nothing allocates until the arrays are shortened). */
	for (index = 0; index < count; index++) {
		vm_object_elements(vm_object_now(names))[index] = kept[index];
		vm_object_elements(vm_object_now(values))[index] = kept[length + index];
		vm_object_elements(vm_object_now(priorities))[index] = kept[length * 2U + index];
	}
	free(kept);
	free(whole);
	vm_write_range(realm->heap, names, vm_object_elements(vm_object_now(names)), count);
	vm_write_range(realm->heap, values, vm_object_elements(vm_object_now(values)), count);
	vm_write_range(realm->heap, priorities, vm_object_elements(vm_object_now(priorities)), count);
	if (count == length)
		return 0;

	/* The names are as many as the winners. */
	status = vm_array_set_length(realm->heap, vm_object_of(list->names), count);
	if (status != 0)
		return status;

	/* The values. */
	status = vm_array_set_length(realm->heap, vm_object_of(list->values), count);
	if (status != 0)
		return status;

	/* Succeeded: and the priorities. */
	status = vm_array_set_length(realm->heap, vm_object_of(list->priorities), count);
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

/*
 * Reads a property name from its UTF-16 units as the inline style does: the
 * units are changed to the standard spelling (lower case, but a custom
 * property's as it is; an alias becomes its standard name) and *name is its
 * atom.
 */
int
bind_style_property_name(
	struct vm_realm *realm,
	struct wb_units *units,
	struct vm_string **name)
{
	int status;

	/* The inline style's own reading. */
	status = style_property_name(realm, units, name);
	if (status != 0)
		return status;

	/* Succeeded: the name. */
	return 0;
}

/* Tells whether the style engine reads a property with a value, outside quirks mode. */
int
bind_style_valid(
	struct vm_realm *realm,
	const struct vm_string *name,
	const struct vm_string *value,
	int *valid)
{
	int status;

	/* The inline style's own check. */
	status = style_valid(realm, name, value, 0, valid);
	if (status != 0)
		return status;

	/* Succeeded: the answer is in *valid. */
	return 0;
}

/* Reports a property's value in an element's declarations, or undefined when they do not declare it. */
int
bind_style_declared_text(
	struct vm_realm *realm,
	struct dom_element *element,
	struct vm_string *name,
	vm_value *result)
{
	int status;

	/* What getPropertyValue reads. */
	status = style_declared(realm, element, name, result);
	if (status != 0)
		return status;

	/* Succeeded: the value, or undefined. */
	return 0;
}

/*
 * Declares a property of an element's style as setProperty does, without a
 * priority.  The caller keeps the name and the value alive.
 */
int
bind_style_put(
	struct vm_realm *realm,
	struct dom_element *element,
	struct vm_string *name,
	struct vm_string *value)
{
	int status;

	/* The name must be a property's as it is, or a custom property's of name characters. */
	if (!style_name_settable(name))
		return 0;

	/* The inline style's own write. */
	status = style_set(realm, element, name, value, 0);
	if (status != 0)
		return status;

	/* Succeeded: the property is set. */
	return 0;
}

/* Takes a property's declarations off an element's style as removeProperty does. */
int
bind_style_take_off(
	struct vm_realm *realm,
	struct dom_element *element,
	struct vm_string *name)
{
	vm_value old_value;
	size_t mark;
	int status;

	/* The old value, which the removal gives, is not used. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &old_value);
	status = style_remove(realm, element, name, &old_value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the property is gone. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports the names of an element's declarations in their order, in a new array. */
int
bind_style_names(
	struct vm_realm *realm,
	struct dom_element *element,
	vm_value *result)
{
	struct style_list list;
	struct vm_object *array;
	vm_value names;
	size_t mark;
	uint32_t index;
	uint32_t length;
	int status;

	/* The declarations, and the array they are copied to, are read after calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &list.names);
	vm_pin_local(realm->heap, &list.values);
	vm_pin_local(realm->heap, &list.priorities);
	vm_pin_local(realm->heap, &names);
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A copy, so that the declarations' own array never leaves this file. */
	status = bind_array_create(realm, &array);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	names = vm_value_cell(array);
	length = vm_object_of(list.names)->length;
	for (index = 0; index < length; index++) {
		status = vm_object_define(realm->heap, vm_object_of(names), vm_value_int32((int32_t)index),
					  vm_object_elements(vm_object_of(list.names))[index], VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the names. */
	*result = names;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Tells whether a property's name is a shorthand's. */
int
bind_style_is_shorthand(
	const struct vm_string *name)
{
	const struct style_expansion *expansion;

	/* The inline style's table of shorthands. */
	expansion = style_expansion_of(name);
	if (expansion == NULL)
		return 0;

	/* Succeeded: it is a shorthand. */
	return 1;
}

/* Tells whether the style engine reads a property with a value. */
static int
style_valid(
	struct vm_realm *realm,
	const struct vm_string *name,
	const struct vm_string *value,
	int quirks,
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
		status = style_valid_text(realm, text.data, text.length, quirks, valid);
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
	int quirks,
	int *valid)
{
	struct bind_window *window;
	struct style_memo_entry *entry;
	uint32_t hash;
	size_t at;
	int mode;
	int status;

	/* The answer the window's memo has for this declaration and mode, or the engine's. */
	mode = quirks != 0;
	window = bind_window_of(realm);
	entry = NULL;
	if (window != NULL && length <= STYLE_MEMO_UNITS) {
		if (window->style_memo == NULL)
			window->style_memo = calloc(1, sizeof(*window->style_memo));
		if (window->style_memo != NULL) {
			hash = (2166136261U ^ (uint32_t)mode) * 16777619U;
			for (at = 0; at < length; at++)
				hash = (hash ^ text[at]) * 16777619U;
			entry = &window->style_memo->entries[hash & (STYLE_MEMO_ENTRIES - 1U)];
			if (entry->length == length && entry->length != 0 &&
			    entry->quirks == (uint8_t)mode &&
			    memcmp(entry->units, text, length * sizeof(uint16_t)) == 0) {
				*valid = entry->valid;
				return 0;
			}
		}
	}
	status = css_declaration_valid_quirks(realm->heap, text, length, mode, valid);
	if (status == 0 && entry != NULL) {
		entry->length = (uint16_t)length;
		entry->valid = (uint8_t)(*valid != 0);
		entry->quirks = (uint8_t)mode;
		memcpy(entry->units, text, length * sizeof(uint16_t));
	}
	if (status != 0)
		return status;

	/* Succeeded: the answer is in *valid. */
	return 0;
}

/* Normalizes quirks-mode unitless lengths and hashless colors into standard CSSOM text. */
static int
style_canonical_quirks(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units property;
	struct wb_units source;
	struct wb_units canonical;
	int handled;
	int status;

	/* A custom property's value is kept as written. */
	*out = value;
	if (style_name_starts(name, "--"))
		return 0;
	wb_units_init(&property);
	wb_units_init(&source);
	wb_units_init(&canonical);
	handled = 0;
	status = vm_string_append_units(name, &property);
	if (status == 0)
		status = vm_string_append_units(value, &source);
	if (status == 0)
		status = css_quirks_value_serialize(property.data, property.length, source.data, source.length, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	wb_units_release(&source);
	wb_units_release(&property);
	if (status != 0)
		return status;

	/* Succeeded: *out holds the normalized value or the original untouched value. */
	return 0;
}

/*
 * Tells whether the numbers of a property's value may be written otherwise in a public view (style_canonical_factor):
 * a custom property's are kept, and a value whose numbers are all already written as that view writes them is not
 * worth tokenizing.  A false answer of 1 only costs time.
 */
static int
style_number_maybe(
	const struct vm_string *name,
	const struct vm_string *value)
{
	uint32_t index;
	uint32_t length;
	uint32_t integer;
	uint32_t fraction;
	uint32_t zeros;
	uint32_t significant;
	uint32_t at;
	uint16_t unit;
	uint16_t next;
	int negative;
	int nonzero;

	/* A custom property's value is kept as it is written. */
	if (style_name_starts(name, "--"))
		return 0;

	length = value->length;
	index = 0;
	while (index < length) {
		unit = vm_string_at(value, index);
		next = index + 1U < length ? vm_string_at(value, index + 1U) : 0;

		/* A number starts with a digit, a dot and a digit, or a sign and either; not inside an identifier or a hash. */
		if (index != 0 && (style_ident_unit(vm_string_at(value, index - 1U)) || vm_string_at(value, index - 1U) == '#')) {
			index++;
			continue;
		}
		at = index;
		negative = 0;
		if (unit == '+' || unit == '-') {
			if (!((next >= '0' && next <= '9') || (next == '.' && at + 2U < length &&
			    vm_string_at(value, at + 2U) >= '0' && vm_string_at(value, at + 2U) <= '9'))) {
				index++;
				continue;
			}
			if (unit == '+')
				return 1;
			negative = 1;
			at++;
		} else if (!((unit >= '0' && unit <= '9') || (unit == '.' && next >= '0' && next <= '9'))) {
			index++;
			continue;
		}

		/* The integer part: a leading zero before more digits, or seven digits or more, is written otherwise. */
		integer = 0;
		nonzero = 0;
		while (at < length && vm_string_at(value, at) >= '0' && vm_string_at(value, at) <= '9') {
			if (vm_string_at(value, at) != '0')
				nonzero = 1;
			if (integer == 0 && vm_string_at(value, at) == '0' && at + 1U < length &&
			    vm_string_at(value, at + 1U) >= '0' && vm_string_at(value, at + 1U) <= '9')
				return 1;
			integer++;
			at++;
		}
		if (integer >= 7U)
			return 1;
		if (integer == 0)
			return 1;

		/* The fraction: empty, ending in zero, many significant digits, or many zeros after a zero integer part. */
		fraction = 0;
		zeros = 0;
		if (at < length && vm_string_at(value, at) == '.') {
			at++;
			while (at < length && vm_string_at(value, at) >= '0' && vm_string_at(value, at) <= '9') {
				if (vm_string_at(value, at) != '0')
					nonzero = 1;
				else if (fraction == zeros)
					zeros++;
				fraction++;
				at++;
			}
			if (fraction == 0 || vm_string_at(value, at - 1U) == '0')
				return 1;
			significant = nonzero && integer == 1U && vm_string_at(value, index + negative) == '0' ?
			    fraction - zeros : integer + fraction;
			if (significant >= 7U)
				return 1;
			if (integer == 1U && vm_string_at(value, index + negative) == '0' && zeros >= 4U)
				return 1;
		}

		/* An exponent. */
		if (at < length && (vm_string_at(value, at) == 'e' || vm_string_at(value, at) == 'E') && at + 1U < length) {
			next = vm_string_at(value, at + 1U);
			if ((next >= '0' && next <= '9') ||
			    ((next == '+' || next == '-') && at + 2U < length &&
			    vm_string_at(value, at + 2U) >= '0' && vm_string_at(value, at + 2U) <= '9'))
				return 1;
		}

		/* A negative zero. */
		if (negative && !nonzero)
			return 1;

		/* A unit with an upper-case letter. */
		while (at < length && style_ident_unit(vm_string_at(value, at))) {
			unit = vm_string_at(value, at);
			if (unit >= 'A' && unit <= 'Z')
				return 1;
			at++;
		}
		index = at > index ? at : index + 1U;
	}

	/* Every number is written as a public view writes it. */
	return 0;
}

/* Tells whether a property's plain numbers are whole ones, which a public view writes in full. */
static int
style_integer_name(
	const struct vm_string *name,
	const char *ascii)
{
	static const char *const names[] = {
		"z-index", "order", "orphans", "widows", "column-count", "columns",
		"counter-increment", "counter-reset", "counter-set",
		"grid-row-start", "grid-row-end", "grid-column-start", "grid-column-end",
		"grid-row", "grid-column", "grid-area", "grid-template-rows", "grid-template-columns",
		"grid-template", "grid", "-webkit-line-clamp", "line-clamp", "font-feature-settings",
	};
	size_t index;

	/* The name given as a string or as ASCII. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		if (name != NULL && vm_string_equal_ascii(name, names[index]))
			return 1;
		if (ascii != NULL && strcmp(ascii, names[index]) == 0)
			return 1;
	}

	/* Its numbers are numbers. */
	return 0;
}

/*
 * Tells whether a property's plain zeros outside any function are lengths, which a public view writes as 0px: its
 * value takes no plain number there.
 */
static int
style_zero_length_name(
	const struct vm_string *name,
	const char *ascii)
{
	static const char *const prefixes[] = {
		"margin", "padding", "inset", "scroll-margin", "scroll-padding", "outline", "background", "border",
		"-webkit-text-stroke",
	};
	static const char *const suffixes[] = {
		"-radius", "gap", "flex-basis", "perspective", "column-width", "shape-margin", "mask-position", "mask-size",
	};
	static const char *const names[] = {
		"width", "height", "min-width", "max-width", "min-height", "max-height", "inline-size", "block-size",
		"min-inline-size", "max-inline-size", "min-block-size", "max-block-size", "top", "right", "bottom", "left",
		"font-size", "vertical-align", "letter-spacing", "word-spacing", "text-indent", "text-decoration",
		"text-decoration-thickness", "text-underline-offset", "translate", "offset-distance",
		"grid-template-columns", "grid-template-rows", "grid-auto-columns", "grid-auto-rows", "mask", "-webkit-mask",
		"overflow-clip-margin",
	};
	char text[STYLE_NAME_MAX];
	size_t length;
	size_t index;

	/* The name in ASCII; a longer one, or one with another unit, is no such property. */
	if (name != NULL) {
		if (name->length >= STYLE_NAME_MAX)
			return 0;
		for (index = 0; index < name->length; index++) {
			if (vm_string_at(name, index) == 0 || vm_string_at(name, index) > 0x7f)
				return 0;
			text[index] = (char)vm_string_at(name, index);
		}
		text[index] = '\0';
		ascii = text;
	}
	length = strlen(ascii);

	/* A border's image takes numbers. */
	if (strncmp(ascii, "border-image", 12) == 0)
		return 0;
	for (index = 0; index < sizeof(prefixes) / sizeof(prefixes[0]); index++) {
		if (strncmp(ascii, prefixes[index], strlen(prefixes[index])) == 0)
			return 1;
	}
	for (index = 0; index < sizeof(suffixes) / sizeof(suffixes[0]); index++) {
		if (length >= strlen(suffixes[index]) && strcmp(ascii + length - strlen(suffixes[index]), suffixes[index]) == 0)
			return 1;
	}
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		if (strcmp(ascii, names[index]) == 0)
			return 1;
	}

	/* Its plain zeros are numbers. */
	return 0;
}

/* Writes the numbers of the text of units from a place on as a public view shows them. */
static int
style_canonical_numbers(
	struct wb_units *units,
	size_t from,
	int integers,
	int zero_lengths)
{
	struct wb_units canonical;
	int handled;
	int status;

	wb_units_init(&canonical);
	status = css_number_serialize(units->data + from, units->length - from, integers, zero_lengths, &canonical, &handled);
	if (status == 0 && handled) {
		units->length = from;
		status = wb_units_append(units, canonical.data, canonical.length);
	}
	wb_units_release(&canonical);
	return status;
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
	uint32_t index;
	int zeros;
	int called;
	int handled;
	int status;

	/*
	 * A custom property, and a value whose numbers are already so written, keep their representation; a zero
	 * may be a length that is written with its unit, as may one in a function.
	 */
	*out = value;
	zeros = 0;
	for (index = 0; index < value->length && !zeros; index++)
		zeros = vm_string_at(value, index) == '0';
	called = 0;
	for (index = 0; index < value->length && zeros && !called; index++)
		called = vm_string_at(value, index) == '(';
	if (called && style_name_starts(name, "--"))
		called = 0;
	zeros = zeros && style_zero_length_name(name, NULL);
	if (!zeros && !called && !style_number_maybe(name, value))
		return 0;
	wb_units_init(&source);
	wb_units_init(&canonical);
	status = vm_string_append_units(value, &source);
	if (status != 0)
		goto cleanup;
	status = css_number_serialize(source.data, source.length, style_integer_name(name, NULL), zeros, &canonical, &handled);
	if (status != 0)
		goto cleanup;
	if (handled) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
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

/* Converts a percentage value on an opacity property to its canonical number form. */
static int
style_canonical_opacity(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	char text[64];
	char formatted[64];
	char *end;
	double number;
	size_t index;
	uint16_t unit;

	/* Only the five alpha-value opacity properties with a trailing '%'. */
	*out = value;
	if (!vm_string_equal_ascii(name, "opacity") &&
	    !vm_string_equal_ascii(name, "fill-opacity") &&
	    !vm_string_equal_ascii(name, "stroke-opacity") &&
	    !vm_string_equal_ascii(name, "stop-opacity") &&
	    !vm_string_equal_ascii(name, "flood-opacity"))
		return 0;
	if (value->length < 2U || value->length >= sizeof(text) || vm_string_at(value, value->length - 1U) != '%')
		return 0;

	/* Copies the numeric prefix before '%' and parses it as a finite number. */
	for (index = 0; index + 1U < value->length; index++) {
		unit = vm_string_at(value, index);
		if (unit >= 0x80U)
			return 0;
		text[index] = (char)unit;
	}
	text[index] = '\0';
	end = NULL;
	number = strtod(text, &end);
	if (end == NULL || *end != '\0' || number != number || number - number != 0.0)
		return 0;

	/* Converts percentage to number without clamping; avoids -0. */
	number /= 100.0;
	if (number == 0.0)
		number = 0.0;
	snprintf(formatted, sizeof(formatted), "%g", number);
	*out = vm_atom_from_ascii(realm->heap, formatted);
	if (*out == NULL)
		return ENOMEM;
	return 0;
}

/* Reorders "<side> legacy" on justify-items into canonical "legacy <side>". */
static int
style_canonical_legacy(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	const char *canonical;

	*out = value;
	if (!vm_string_equal_ascii(name, "justify-items"))
		return 0;
	canonical = NULL;
	if (vm_string_equal_ascii(value, "center legacy"))
		canonical = "legacy center";
	else if (vm_string_equal_ascii(value, "left legacy"))
		canonical = "legacy left";
	else if (vm_string_equal_ascii(value, "right legacy"))
		canonical = "legacy right";
	if (canonical == NULL)
		return 0;
	*out = vm_atom_from_ascii(realm->heap, canonical);
	if (*out == NULL)
		return ENOMEM;
	return 0;
}

/* Canonicalizes timing-function steps(), rotate axis shorthands, and font-family quoting. */
static int
style_canonical_misc(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units canonical;
	int handled;
	int status;

	*out = value;
	wb_units_init(&canonical);
	handled = 0;
	status = css_value_canonical(name, value, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	return status;
}

/*
 * Puts a value in the canonical form the style engine gives the
 * properties it writes so (another property's value, and a custom
 * property's, as it is); the setters and the declarations read from text
 * both keep this form.
 */
static int
style_canonical_value(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	static int (*const steps[])(struct vm_realm *, const struct vm_string *, struct vm_string *, struct vm_string **) = {
		style_canonical_overflow,
		style_canonical_gutter,
		style_canonical_box_edge,
		style_canonical_display,
		style_canonical_decoration_line,
		style_canonical_scroll_snap,
		style_canonical_grid_empty_lines,
		style_canonical_grid_auto_flow,
		style_canonical_grid_placement,
		style_canonical_flex,
		style_canonical_anchor,
		style_canonical_timeline,
		style_canonical_filter,
		style_canonical_contain,
		style_canonical_shadow,
		style_canonical_offset,
		style_canonical_shape,
		style_canonical_color_url,
		style_canonical_case,
		style_canonical_border_image,
		style_canonical_gradient,
		style_canonical_size,
		style_canonical_whole,
		style_canonical_list_style,
		style_canonical_opacity,
		style_canonical_legacy,
		style_canonical_misc,
	};
	struct vm_cell *root;
	size_t index;
	int status;

	/* A custom property's value is kept as it is written. */
	*out = value;
	if (style_name_starts(name, "--"))
		return 0;

	/* The value made by one step stays alive while the later ones allocate. */
	root = &value->cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	for (index = 0; index < sizeof(steps) / sizeof(steps[0]); index++) {
		status = steps[index](realm, name, *out, out);
		if (status != 0)
			break;
		root = &(*out)->cell;
	}
	vm_heap_remove_root(realm->heap, &root);
	return status;
}

/* Whether a value has a hex color, or the name of a color function, url( or -set( in any letter case ("lab(" finds oklab() too). */
static int
style_value_may_have_color_url(const struct vm_string *value)
{
	static const char *const names[] = { "url(", "rgb", "hsl", "hwb", "-set(", "lab(", "lch(", "color(", "color-mix(", "contrast-color(" };
	uint32_t index;
	uint32_t at;
	uint32_t length;
	uint16_t unit;
	uint16_t other;
	size_t name;

	for (index = 0; index < value->length; index++) {
		unit = vm_string_at(value, index);
		if (unit == '#')
			return 1;
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + ('a' - 'A'));
		for (name = 0; name < sizeof(names) / sizeof(names[0]); name++) {
			if (unit != (uint16_t)names[name][0])
				continue;
			length = (uint32_t)strlen(names[name]);
			if (index + length > value->length)
				continue;
			for (at = 1; at < length; at++) {
				other = vm_string_at(value, index + at);
				if (other >= 'A' && other <= 'Z')
					other = (uint16_t)(other + ('a' - 'A'));
				if (other != (uint16_t)names[name][at])
					break;
			}
			if (at == length)
				return 1;
		}
	}
	return 0;
}

/* Writes the colors of a value as rgb() or rgba() and its addresses as quoted url()s, as other browsers serialize them. */
static int
style_canonical_color_url(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units source;
	struct wb_units canonical;
	int handled;
	int status;

	/* Only a hex color, a color function or an address can change. */
	(void)name;
	*out = value;
	if (!style_value_may_have_color_url(value))
		return 0;
	wb_units_init(&source);
	wb_units_init(&canonical);
	status = vm_string_append_units(value, &source);
	if (status == 0)
		status = css_color_url_serialize(source.data, source.length, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	wb_units_release(&source);
	return status;
}

/* Puts the units, function names and keywords of a value in the letter case other browsers write them in. */
static int
style_canonical_case(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units source;
	struct wb_units property;
	struct wb_units canonical;
	uint32_t index;
	uint16_t unit;
	int handled;
	int status;

	/* A value without an upper-case letter or a transform function named for an axis is already in this form. */
	*out = value;
	for (index = 0; index < value->length; index++) {
		unit = vm_string_at(value, index);
		if (unit >= 'A' && unit <= 'Z')
			break;
		/* The ex(, ey(, ez(, wx( and wy( endings of the axis function names. */
		if ((unit == 'x' || unit == 'y' || unit == 'z') && index > 0 && index + 1U < value->length &&
		    vm_string_at(value, index + 1U) == '(' &&
		    (vm_string_at(value, index - 1U) == 'e' ||
		     (unit != 'z' && vm_string_at(value, index - 1U) == 'w')))
			break;
	}
	if (index == value->length)
		return 0;
	wb_units_init(&source);
	wb_units_init(&property);
	wb_units_init(&canonical);
	status = vm_string_append_units(value, &source);
	if (status == 0)
		status = vm_string_append_units(name, &property);
	if (status == 0)
		status = css_case_serialize(property.data, property.length, source.data, source.length, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	wb_units_release(&property);
	wb_units_release(&source);
	return status;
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
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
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
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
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
	*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
	wb_units_release(&canonical);
	if (*out == NULL)
		return ENOMEM;
	return 0;
}

/*
 * Writes scroll-snap-align as one keyword when its two are the same, and scroll-snap-type without proximity (the
 * default), in lowercase; a value of var() or of another property stays.
 */
static int
style_canonical_scroll_snap(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	static const char *const keywords[] = { "none", "start", "end", "center", "x", "y", "block", "inline", "both", "mandatory", "proximity" };
	struct wb_units source;
	struct wb_units made;
	const char *first;
	const char *second;
	size_t space;
	size_t index;
	size_t length;
	int align;
	int status;

	*out = value;
	align = vm_string_equal_ascii(name, "scroll-snap-align");
	if (!align && !vm_string_equal_ascii(name, "scroll-snap-type"))
		return 0;

	/* The two words, each one of the keywords (anything else, var() too, stays as written). */
	wb_units_init(&source);
	status = vm_string_append_units(value, &source);
	if (status != 0) {
		wb_units_release(&source);
		return status;
	}
	for (space = 0; space < source.length && source.data[space] != ' '; space++)
		continue;
	first = NULL;
	second = NULL;
	for (index = 0; index < sizeof(keywords) / sizeof(keywords[0]); index++) {
		length = strlen(keywords[index]);
		if (space == length && style_units_is(source.data, space, keywords[index]))
			first = keywords[index];
		if (source.length == space + 1U + length && style_units_is(source.data + space + 1U, length, keywords[index]))
			second = keywords[index];
	}
	wb_units_release(&source);
	if (first == NULL || second == NULL)
		return 0;
	if (align ? first != second : strcmp(second, "proximity") != 0)
		return 0;

	/* The first word alone. */
	wb_units_init(&made);
	for (index = 0; first[index] != '\0'; index++) {
		uint16_t unit = (unsigned char)first[index];

		status = wb_units_append(&made, &unit, 1);
		if (status != 0)
			break;
	}
	if (status == 0) {
		*out = vm_string_fixed_units(realm->heap, made.data, made.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&made);
	return status;
}

/* Writes a longhand of border-image shortest, as other browsers do (css_border_image_tidy). */
static int
style_canonical_border_image(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units made;
	int handled;
	int status;

	*out = value;
	if (!style_name_starts(name, "border-image-") || style_wide_keyword(value))
		return 0;
	wb_units_init(&made);
	status = css_border_image_tidy(name, value, &made, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, made.data, made.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&made);
	return status;
}

/* Writes the gradients of an image property's value as they are serialized (css_gradient_tidy). */
static int
style_canonical_gradient(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	static const char *const images[] = {
		"background-image", "background", "mask-image", "border-image-source", "list-style-image", "content"
	};
	static const char word[] = "gradient(";
	struct wb_units made;
	uint32_t at;
	size_t index;
	uint16_t unit;
	int found;
	int handled;
	int named;
	int status;

	/* Only the properties that take an image. */
	*out = value;
	found = 0;
	for (index = 0; index < sizeof(images) / sizeof(images[0]); index++) {
		named = vm_string_equal_ascii(name, images[index]);
		if (named)
			found = 1;
	}
	if (!found || style_wide_keyword(value))
		return 0;

	/* Only a value with a gradient in it, in any letter case. */
	found = 0;
	index = 0;
	for (at = 0; at < value->length && !found; at++) {
		unit = vm_string_at(value, at);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (unit != (unsigned char)word[index])
			index = 0;
		if (unit == (unsigned char)word[index])
			index++;
		if (word[index] == '\0')
			found = 1;
	}
	if (!found)
		return 0;

	/* The value as it is serialized. */
	wb_units_init(&made);
	status = css_gradient_tidy(value, &made, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, made.data, made.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&made);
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
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	for (index = 0; index < 3U; index++)
		wb_units_release(&parts[index]);
	return status;
}

/* Writes scrollbar-gutter's two words in their order, stable then both-edges. */
static int
style_canonical_gutter(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	static const char ordered[] = "stable both-edges";
	uint16_t units[sizeof(ordered) - 1U];
	struct wb_units source;
	size_t index;
	int reversed;
	int status;

	/* Only scrollbar-gutter. */
	*out = value;
	if (!vm_string_equal_ascii(name, "scrollbar-gutter"))
		return 0;

	/* Its two words in either order (any other value stays as written). */
	wb_units_init(&source);
	status = vm_string_append_units(value, &source);
	if (status != 0) {
		wb_units_release(&source);
		return status;
	}
	reversed = style_units_is(source.data, source.length, "both-edges stable");
	if (!reversed)
		reversed = style_units_is(source.data, source.length, ordered);
	wb_units_release(&source);
	if (!reversed)
		return 0;

	/* The ordered spelling. */
	for (index = 0; index < sizeof(ordered) - 1U; index++)
		units[index] = (unsigned char)ordered[index];
	*out = vm_string_fixed_units(realm->heap, units, sizeof(ordered) - 1U);
	if (*out == NULL)
		return ENOMEM;

	/* Succeeded: the words are in order. */
	return 0;
}

/* Writes text-box-edge's "text text" as the one word it means. */
static int
style_canonical_box_edge(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	static const uint16_t word[] = { 't', 'e', 'x', 't' };
	struct wb_units source;
	int doubled;
	int status;

	/* Only text-box-edge. */
	*out = value;
	if (!vm_string_equal_ascii(name, "text-box-edge"))
		return 0;

	/* Whether the text is named for both sides. */
	wb_units_init(&source);
	status = vm_string_append_units(value, &source);
	if (status != 0) {
		wb_units_release(&source);
		return status;
	}
	doubled = style_units_is(source.data, source.length, "text text");
	wb_units_release(&source);
	if (!doubled)
		return 0;

	/* The one word. */
	*out = vm_string_fixed_units(realm->heap, word, sizeof(word) / sizeof(word[0]));
	if (*out == NULL)
		return ENOMEM;

	/* Succeeded: the value is the one word. */
	return 0;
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
			*out = vm_string_fixed_units(realm->heap, source.data, split);
			if (*out == NULL)
				status = ENOMEM;
		}
	}
	wb_units_release(&source);
	return status;
}

/*
 * Puts the whitespace of a value in the form other browsers serialize it
 * in: whitespace or a comment between two components is one space, there
 * is none just inside parentheses or brackets nor before a comma, and a
 * comma is followed by one space.  Strings, escapes and a url() without
 * quotes are kept as they are, and so is a custom property's value or one
 * with var(), env(), attr() or if() (other browsers keep those as written).
 */
static int
style_canonical_space(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	static const uint16_t blank = 0x20U;
	struct wb_units source;
	struct wb_units canonical;
	size_t index;
	size_t end;
	size_t last;
	uint16_t unit;
	int space;
	int status;

	/* Only a standard property's value without a function that substitutes later. */
	*out = value;
	if (style_name_starts(name, "--") || style_space_plain(value))
		return 0;
	wb_units_init(&source);
	wb_units_init(&canonical);
	status = vm_string_append_units(value, &source);
	if (status != 0 || style_substitutes(&source))
		goto cleanup;

	space = 0;
	index = 0;
	while (index < source.length) {
		unit = source.data[index];

		/* Whitespace and comments only separate components. */
		if (style_is_space(unit)) {
			space = 1;
			index++;
			continue;
		}
		if (unit == '/' && index + 1U < source.length && source.data[index + 1U] == '*') {
			end = index + 2U;
			while (end + 1U < source.length && !(source.data[end] == '*' && source.data[end + 1U] == '/'))
				end++;
			index = end + 2U < source.length ? end + 2U : source.length;
			space = 1;
			continue;
		}

		/* One space between two components, but none inside a block's brackets or before a comma. */
		if (space && canonical.length != 0U && unit != ')' && unit != ']' && unit != ',' &&
		    canonical.data[canonical.length - 1U] != '(' && canonical.data[canonical.length - 1U] != '[') {
			status = wb_units_append(&canonical, &blank, 1U);
			if (status != 0)
				goto cleanup;
		}
		space = unit == ',';

		/* A url() without quotes keeps what is inside, without the whitespace at its ends. */
		end = style_component_end(&source, index);
		if (end == index + 4U && source.data[index + 3U] == '(' &&
		    (source.data[index] | 0x20U) == 'u' && (source.data[index + 1U] | 0x20U) == 'r' && (source.data[index + 2U] | 0x20U) == 'l') {
			while (end < source.length && style_is_space(source.data[end]))
				end++;
			if (end < source.length && source.data[end] != '"' && source.data[end] != '\'') {
				status = wb_units_append(&canonical, source.data + index, 4U);
				if (status != 0)
					goto cleanup;
				index = end;
				while (end < source.length && source.data[end] != ')')
					end++;
				last = end;
				while (last > index && style_is_space(source.data[last - 1U]))
					last--;
				status = wb_units_append(&canonical, source.data + index, last - index);
				if (status != 0)
					goto cleanup;
				index = end;
				continue;
			}
			end = index + 4U;
		}
		status = wb_units_append(&canonical, source.data + index, end - index);
		if (status != 0)
			goto cleanup;
		index = end;
	}

	/* A new string only when the spacing changed. */
	if (canonical.length != source.length || memcmp(canonical.data, source.data, source.length * sizeof(uint16_t)) != 0) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}

cleanup:
	wb_units_release(&canonical);
	wb_units_release(&source);
	return status;
}

/* Tells whether a value without strings, escapes or a slash already has its whitespace as style_canonical_space puts it. */
static int
style_space_plain(
	const struct vm_string *value)
{
	uint16_t before;
	uint16_t unit;
	size_t at;

	/* The start is as after a space, so a space there is one to take out. */
	before = 0x20U;
	for (at = 0; at < value->length; at++) {
		unit = vm_string_at(value, at);
		switch (unit) {
		case 0x20U:
			if (before == 0x20U || before == '(' || before == '[')
				return 0;
			break;
		case 0x09U:
		case 0x0aU:
		case 0x0cU:
		case 0x0dU:
		case '"':
		case '\'':
		case '\\':
		case '/':
			return 0;
		case ')':
		case ']':
			if (before == 0x20U)
				return 0;
			break;
		case ',':
			if (before == 0x20U || at + 1U == value->length || vm_string_at(value, at + 1U) != 0x20U)
				return 0;
			break;
		default:
			break;
		}
		before = unit;
	}
	return value->length == 0U || before != 0x20U;
}

/* Tells whether a value has a function that other browsers substitute when they compute it (var(), env(), attr(), if()). */
static int
style_substitutes(
	const struct wb_units *source)
{
	static const char *const names[] = { "var", "env", "attr", "if" };
	uint16_t unit;
	size_t at;
	size_t start;
	size_t index;
	size_t which;

	for (at = 0; at < source->length; at++) {
		if (source->data[at] != '(')
			continue;
		start = at;
		while (start > 0 && style_ident_unit(source->data[start - 1U]))
			start--;
		for (which = 0; which < sizeof(names) / sizeof(names[0]); which++) {
			if (strlen(names[which]) != at - start)
				continue;
			for (index = 0; index < at - start; index++) {
				unit = source->data[start + index];
				if (unit >= 'A' && unit <= 'Z')
					unit = (uint16_t)(unit + 0x20U);
				if (unit != (uint16_t)names[which][index])
					break;
			}
			if (index == at - start)
				return 1;
		}
	}
	return 0;
}

/* Tells whether a character can be in an identifier (an escape aside). */
static int
style_ident_unit(
	uint16_t unit)
{
	return (unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z') || (unit >= '0' && unit <= '9') ||
	    unit == '-' || unit == '_' || unit >= 0x80U;
}

/*
 * Finds the end of the component that starts at a place and is copied
 * whole: a string to its closing quote, an escape (a hexadecimal one with
 * the whitespace that ends it), the name of a function with its
 * parenthesis, or one character.
 */
static size_t
style_component_end(
	const struct wb_units *source,
	size_t index)
{
	uint16_t quote;
	uint16_t unit;
	size_t end;
	size_t digits;

	unit = source->data[index];
	end = index + 1U;
	if (unit == '"' || unit == '\'') {
		quote = unit;
		while (end < source->length && source->data[end] != quote)
			end += source->data[end] == '\\' && end + 1U < source->length ? 2U : 1U;
		return end < source->length ? end + 1U : source->length;
	}
	if (unit == '\\') {
		if (end == source->length)
			return end;
		for (digits = 0; digits < 6U && end < source->length; digits++, end++) {
			unit = source->data[end];
			if (!((unit >= '0' && unit <= '9') || ((unit | 0x20U) >= 'a' && (unit | 0x20U) <= 'f')))
				break;
		}
		if (digits == 0U)
			return end + 1U;
		if (end + 1U < source->length && source->data[end] == '\r' && source->data[end + 1U] == '\n')
			return end + 2U;
		if (end < source->length && style_is_space(source->data[end]))
			return end + 1U;
		return end;
	}
	if (style_ident_unit(unit) && (index == 0U || !style_ident_unit(source->data[index - 1U]))) {
		while (end < source->length && style_ident_unit(source->data[end]))
			end++;
		if (end < source->length && source->data[end] == '(')
			return end + 1U;
		return index + 1U;
	}
	return end;
}

/* Puts a display value of more than one keyword in its one-keyword form, with its keywords in lower case. */
static int
style_canonical_display(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	static const char *const inners[] = { "flow", "flow-root", "table", "flex", "grid", "ruby", "math" };
	static const char *const blocks[] = { "block", "flow-root", "table", "flex", "grid", "block ruby", "block math" };
	static const char *const inlines[] = { "inline", "inline-block", "inline-table", "inline-flex", "inline-grid", "ruby", "math" };
	char words[3][16];
	const char *canonical;
	uint16_t unit;
	size_t index;
	size_t length;
	size_t count;
	size_t at;
	int outer;
	int inner;
	int list;

	/* The keywords, each of letters and hyphens (an escaped one is kept as written). */
	*out = value;
	if (!vm_string_equal_ascii(name, "display"))
		return 0;
	count = 0;
	index = 0;
	while (index < value->length) {
		while (index < value->length && style_is_space(vm_string_at(value, index)))
			index++;
		if (index == value->length)
			break;
		if (count == 3U)
			return 0;
		length = 0;
		while (index < value->length && !style_is_space(vm_string_at(value, index))) {
			unit = vm_string_at(value, index);
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit + 0x20U);
			if (length == sizeof(words[0]) - 1U || !((unit >= 'a' && unit <= 'z') || unit == '-'))
				return 0;
			words[count][length++] = (char)unit;
			index++;
		}
		words[count++][length] = '\0';
	}
	if (count == 0U)
		return 0;

	/* One keyword: flow is block. */
	canonical = words[0];
	if (count == 1U && strcmp(words[0], "flow") == 0)
		canonical = "block";

	/* More: the outer type, the inner type and list-item, each once. */
	if (count > 1U) {
		outer = -1;
		inner = -1;
		list = 0;
		for (at = 0; at < count; at++) {
			for (index = 0; index < sizeof(inners) / sizeof(inners[0]); index++) {
				if (strcmp(words[at], inners[index]) == 0)
					break;
			}
			if ((strcmp(words[at], "block") == 0 || strcmp(words[at], "inline") == 0) && outer < 0)
				outer = words[at][1] == 'n';
			else if (index < sizeof(inners) / sizeof(inners[0]) && inner < 0)
				inner = (int)index;
			else if (strcmp(words[at], "list-item") == 0 && !list)
				list = 1;
			else
				return 0;
		}
		if (list && inner > 1)
			return 0;
		if (inner < 0)
			inner = 0;
		if (list && outer == 1)
			canonical = inner == 1 ? "inline flow-root list-item" : "inline list-item";
		else if (list)
			canonical = inner == 1 ? "flow-root list-item" : "list-item";
		else
			canonical = blocks[inner];

		/* An inline outer type, or ruby or math alone (whose outer type is inline), takes the inline name. */
		if (!list && (outer == 1 || (outer < 0 && inner >= 5)))
			canonical = inlines[inner];
	}

	/* A new string only when it differs. */
	if (vm_string_equal_ascii(value, canonical))
		return 0;
	*out = vm_atom_from_ascii(realm->heap, canonical);
	if (*out == NULL)
		return ENOMEM;
	return 0;
}

/* Takes the comments out of a value (for a custom property, only leading and trailing comments and whitespace). */
static int
style_canonical_comments(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units source;
	struct wb_units canonical;
	size_t start;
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

	/* A custom property strips only leading and trailing whitespace and comments, preserving interior ones. */
	if (style_name_starts(name, "--")) {
		start = 0;
		end = source.length;
		style_trim_comments(source.data, &start, &end);
		if (start != 0 || end != source.length) {
			*out = vm_string_fixed_units(realm->heap, source.data + start, end - start);
			if (*out == NULL)
				status = ENOMEM;
		}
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
	*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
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
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	return status;
}

/* Writes a value of a scroll timeline property in its canonical form (css/timeline.c). */
static int
style_canonical_timeline(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units canonical;
	int handled;
	int status;

	/* Only the names the scroll timelines' properties start with. */
	*out = value;
	if (!style_name_starts(name, "animation-") && !style_name_starts(name, "scroll-timeline") &&
	    !style_name_starts(name, "view-timeline") && !style_name_starts(name, "timeline-"))
		return 0;

	/* The canonical text. */
	wb_units_init(&canonical);
	status = css_timeline_canonical(realm->heap, name, value, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	return status;
}

/* Puts a contain keyword list in its canonical order (another property's value as it is). */
static int
style_canonical_contain(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units canonical;
	int handled;
	int status;

	*out = value;
	if (!vm_string_equal_ascii(name, "contain"))
		return 0;
	if (style_wide_keyword(value))
		return 0;
	wb_units_init(&canonical);
	status = css_contain_canonical(name, value, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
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
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	return status;
}

/* Puts a text or box shadow list in its canonical form (another property's value as it is). */
static int
style_canonical_shadow(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units canonical;
	int handled;
	int status;

	*out = value;
	if ((!vm_string_equal_ascii(name, "text-shadow") && !vm_string_equal_ascii(name, "box-shadow")) ||
	    style_wide_keyword(value))
		return 0;
	wb_units_init(&canonical);
	status = css_shadow_canonical(name, value, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	return status;
}

/* Puts a basic shape and reference box in their canonical form (another property's value as it is). */
static int
style_canonical_shape(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units canonical;
	int handled;
	int status;

	*out = value;
	if ((!vm_string_equal_ascii(name, "clip-path") && !vm_string_equal_ascii(name, "-webkit-clip-path") &&
	    !vm_string_equal_ascii(name, "shape-outside")) || style_wide_keyword(value))
		return 0;
	wb_units_init(&canonical);
	status = css_shape_canonical(name, value, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	return status;
}

/*
 * Puts an offset-path, offset-position, offset-anchor, object-position, transform-origin, background-position or
 * mask-position in its canonical form (another property's value as it is).
 */
static int
style_canonical_offset(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units canonical;
	int handled;
	int status;

	*out = value;
	if ((!vm_string_equal_ascii(name, "offset-path") && !vm_string_equal_ascii(name, "offset-rotate") &&
	    !vm_string_equal_ascii(name, "offset-position") && !vm_string_equal_ascii(name, "offset-anchor") && !vm_string_equal_ascii(name, "object-position") &&
	    !vm_string_equal_ascii(name, "transform-origin") && !vm_string_equal_ascii(name, "-webkit-transform-origin") &&
	    !vm_string_equal_ascii(name, "background-position") && !vm_string_equal_ascii(name, "mask-position") &&
	    !vm_string_equal_ascii(name, "-webkit-mask-position")) ||
	    style_wide_keyword(value))
		return 0;
	wb_units_init(&canonical);
	status = css_offset_canonical(name, value, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}
	wb_units_release(&canonical);
	return status;
}

/* Puts a background's or a mask's size in its canonical form, with both its sides (another property's value as it is). */
static int
style_canonical_size(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units canonical;
	int handled;
	int status;

	*out = value;
	if (!vm_string_equal_ascii(name, "background-size") && !vm_string_equal_ascii(name, "mask-size"))
		return 0;
	wb_units_init(&canonical);
	status = css_whole_size(value, &canonical, &handled);
	if (status == 0 && handled) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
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

/*
 * The shorthands whose longhands are split out of them when a declaration
 * is read and put together again when declarations are written (the order
 * is the longest first, as a set of longhands is tried against it).
 */
#define STYLE_SPLIT_MAX		12U

/* How many top-level components a shorthand's value is read with. */
#define STYLE_PARTS_MAX		4U

/* How many top-level components the value of a shorthand with more of them is read with. */
#define STYLE_PARTS_WIDE	10U

/* How a shorthand's value is shared among its longhands. */
enum style_kind {
	STYLE_KIND_EDGES,	/* the width, style and color of several sides, in that order */
	STYLE_KIND_FOUR,	/* top, right, bottom, left */
	STYLE_KIND_OUTLINE,	/* color, style, width */
	STYLE_KIND_EDGE,	/* the width, style and color of one side */
	STYLE_KIND_TWO,		/* start and end (or x and y, or row and column) */
	STYLE_KIND_FLEX,	/* grow, shrink and basis */
	STYLE_KIND_FLEX_FLOW,	/* direction and wrap */
	STYLE_KIND_DECORATION,	/* line, thickness, style and color */
	STYLE_KIND_GRID_LINE,	/* the start and the end of a line */
	STYLE_KIND_GRID_AREA,	/* row start, column start, row end, column end */
	STYLE_KIND_GRID_TEMPLATE,	/* rows, columns and areas */
	STYLE_KIND_GRID,	/* the template and the auto tracks */
	STYLE_KIND_PLACE_CONTENT,	/* align and justify content, which has fallbacks */
	STYLE_KIND_PLACE,	/* align and justify */
	STYLE_KIND_RADIUS,	/* the corners, each with a horizontal and a vertical radius */
	STYLE_KIND_COLUMNS,	/* width and count */
	STYLE_KIND_LIST,	/* position, image and type */
	STYLE_KIND_POSITION_TRY,	/* order and fallbacks */
	STYLE_KIND_OFFSET,	/* position, path, distance, rotate and anchor */
	STYLE_KIND_INTRINSIC,	/* the width and the height, each of them with auto before it or not */
	STYLE_KIND_EMPHASIS,	/* the style of text-emphasis and its color */
	STYLE_KIND_CONTAINER,	/* container-name and optional / container-type */
	STYLE_KIND_TEXT_WRAP,	/* the mode and the style of text-wrap */
	STYLE_KIND_WHITE_SPACE,	/* the collapse and the mode of white-space */
	STYLE_KIND_TEXT_BOX,	/* the trim and the edge of text-box */
	STYLE_KIND_TIMELINE	/* the lists of a scroll timeline shorthand (css/timeline.c) */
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
	uint8_t family;
	uint8_t count;
	struct style_longhand longhands[STYLE_SPLIT_MAX];
};

static const struct style_expansion style_expansions[] = {
	{ "border", 6, STYLE_KIND_EDGES, STYLE_FAMILY_BORDER, 12, {
	    STYLE_LONGHAND("border-top-width"), STYLE_LONGHAND("border-right-width"), STYLE_LONGHAND("border-bottom-width"), STYLE_LONGHAND("border-left-width"),
	    STYLE_LONGHAND("border-top-style"), STYLE_LONGHAND("border-right-style"), STYLE_LONGHAND("border-bottom-style"), STYLE_LONGHAND("border-left-style"),
	    STYLE_LONGHAND("border-top-color"), STYLE_LONGHAND("border-right-color"), STYLE_LONGHAND("border-bottom-color"), STYLE_LONGHAND("border-left-color") } },
	{ "border-inline", 13, STYLE_KIND_EDGES, STYLE_FAMILY_BORDER, 6, {
	    STYLE_LONGHAND("border-inline-start-width"), STYLE_LONGHAND("border-inline-end-width"),
	    STYLE_LONGHAND("border-inline-start-style"), STYLE_LONGHAND("border-inline-end-style"),
	    STYLE_LONGHAND("border-inline-start-color"), STYLE_LONGHAND("border-inline-end-color") } },
	{ "border-block", 12, STYLE_KIND_EDGES, STYLE_FAMILY_BORDER, 6, {
	    STYLE_LONGHAND("border-block-start-width"), STYLE_LONGHAND("border-block-end-width"),
	    STYLE_LONGHAND("border-block-start-style"), STYLE_LONGHAND("border-block-end-style"),
	    STYLE_LONGHAND("border-block-start-color"), STYLE_LONGHAND("border-block-end-color") } },
	{ "margin", 6, STYLE_KIND_FOUR, STYLE_FAMILY_MARGIN, 4, { STYLE_LONGHAND("margin-top"), STYLE_LONGHAND("margin-right"), STYLE_LONGHAND("margin-bottom"), STYLE_LONGHAND("margin-left") } },
	{ "padding", 7, STYLE_KIND_FOUR, STYLE_FAMILY_PADDING, 4, { STYLE_LONGHAND("padding-top"), STYLE_LONGHAND("padding-right"), STYLE_LONGHAND("padding-bottom"), STYLE_LONGHAND("padding-left") } },
	{ "inset", 5, STYLE_KIND_FOUR, STYLE_FAMILY_INSET, 4, { STYLE_LONGHAND("top"), STYLE_LONGHAND("right"), STYLE_LONGHAND("bottom"), STYLE_LONGHAND("left") } },
	{ "contain-intrinsic-size", 22, STYLE_KIND_INTRINSIC, STYLE_FAMILY_INTRINSIC, 2, { STYLE_LONGHAND("contain-intrinsic-width"), STYLE_LONGHAND("contain-intrinsic-height") } },
	{ "scroll-margin", 13, STYLE_KIND_FOUR, STYLE_FAMILY_SCROLL_MARGIN, 4, { STYLE_LONGHAND("scroll-margin-top"), STYLE_LONGHAND("scroll-margin-right"), STYLE_LONGHAND("scroll-margin-bottom"), STYLE_LONGHAND("scroll-margin-left") } },
	{ "scroll-padding", 14, STYLE_KIND_FOUR, STYLE_FAMILY_SCROLL_PADDING, 4, { STYLE_LONGHAND("scroll-padding-top"), STYLE_LONGHAND("scroll-padding-right"), STYLE_LONGHAND("scroll-padding-bottom"), STYLE_LONGHAND("scroll-padding-left") } },
	{ "border-width", 12, STYLE_KIND_FOUR, STYLE_FAMILY_BORDER, 4, { STYLE_LONGHAND("border-top-width"), STYLE_LONGHAND("border-right-width"), STYLE_LONGHAND("border-bottom-width"), STYLE_LONGHAND("border-left-width") } },
	{ "border-style", 12, STYLE_KIND_FOUR, STYLE_FAMILY_BORDER, 4, { STYLE_LONGHAND("border-top-style"), STYLE_LONGHAND("border-right-style"), STYLE_LONGHAND("border-bottom-style"), STYLE_LONGHAND("border-left-style") } },
	{ "border-color", 12, STYLE_KIND_FOUR, STYLE_FAMILY_BORDER, 4, { STYLE_LONGHAND("border-top-color"), STYLE_LONGHAND("border-right-color"), STYLE_LONGHAND("border-bottom-color"), STYLE_LONGHAND("border-left-color") } },
	{ "outline", 7, STYLE_KIND_OUTLINE, STYLE_FAMILY_OUTLINE, 3, { STYLE_LONGHAND("outline-color"), STYLE_LONGHAND("outline-style"), STYLE_LONGHAND("outline-width") } },
	{ "column-rule", 11, STYLE_KIND_EDGE, STYLE_FAMILY_COLUMN_RULE, 3, { STYLE_LONGHAND("column-rule-width"), STYLE_LONGHAND("column-rule-style"), STYLE_LONGHAND("column-rule-color") } },
	{ "border-top", 10, STYLE_KIND_EDGE, STYLE_FAMILY_BORDER, 3, { STYLE_LONGHAND("border-top-width"), STYLE_LONGHAND("border-top-style"), STYLE_LONGHAND("border-top-color") } },
	{ "border-right", 12, STYLE_KIND_EDGE, STYLE_FAMILY_BORDER, 3, { STYLE_LONGHAND("border-right-width"), STYLE_LONGHAND("border-right-style"), STYLE_LONGHAND("border-right-color") } },
	{ "border-bottom", 13, STYLE_KIND_EDGE, STYLE_FAMILY_BORDER, 3, { STYLE_LONGHAND("border-bottom-width"), STYLE_LONGHAND("border-bottom-style"), STYLE_LONGHAND("border-bottom-color") } },
	{ "border-left", 11, STYLE_KIND_EDGE, STYLE_FAMILY_BORDER, 3, { STYLE_LONGHAND("border-left-width"), STYLE_LONGHAND("border-left-style"), STYLE_LONGHAND("border-left-color") } },
	{ "border-inline-start", 19, STYLE_KIND_EDGE, STYLE_FAMILY_BORDER, 3, { STYLE_LONGHAND("border-inline-start-width"), STYLE_LONGHAND("border-inline-start-style"), STYLE_LONGHAND("border-inline-start-color") } },
	{ "border-inline-end", 17, STYLE_KIND_EDGE, STYLE_FAMILY_BORDER, 3, { STYLE_LONGHAND("border-inline-end-width"), STYLE_LONGHAND("border-inline-end-style"), STYLE_LONGHAND("border-inline-end-color") } },
	{ "border-block-start", 18, STYLE_KIND_EDGE, STYLE_FAMILY_BORDER, 3, { STYLE_LONGHAND("border-block-start-width"), STYLE_LONGHAND("border-block-start-style"), STYLE_LONGHAND("border-block-start-color") } },
	{ "border-block-end", 16, STYLE_KIND_EDGE, STYLE_FAMILY_BORDER, 3, { STYLE_LONGHAND("border-block-end-width"), STYLE_LONGHAND("border-block-end-style"), STYLE_LONGHAND("border-block-end-color") } },
	{ "margin-inline", 13, STYLE_KIND_TWO, STYLE_FAMILY_MARGIN, 2, { STYLE_LONGHAND("margin-inline-start"), STYLE_LONGHAND("margin-inline-end") } },
	{ "margin-block", 12, STYLE_KIND_TWO, STYLE_FAMILY_MARGIN, 2, { STYLE_LONGHAND("margin-block-start"), STYLE_LONGHAND("margin-block-end") } },
	{ "padding-inline", 14, STYLE_KIND_TWO, STYLE_FAMILY_PADDING, 2, { STYLE_LONGHAND("padding-inline-start"), STYLE_LONGHAND("padding-inline-end") } },
	{ "padding-block", 13, STYLE_KIND_TWO, STYLE_FAMILY_PADDING, 2, { STYLE_LONGHAND("padding-block-start"), STYLE_LONGHAND("padding-block-end") } },
	{ "inset-inline", 12, STYLE_KIND_TWO, STYLE_FAMILY_INSET, 2, { STYLE_LONGHAND("inset-inline-start"), STYLE_LONGHAND("inset-inline-end") } },
	{ "inset-block", 11, STYLE_KIND_TWO, STYLE_FAMILY_INSET, 2, { STYLE_LONGHAND("inset-block-start"), STYLE_LONGHAND("inset-block-end") } },
	{ "scroll-margin-inline", 20, STYLE_KIND_TWO, STYLE_FAMILY_SCROLL_MARGIN, 2, { STYLE_LONGHAND("scroll-margin-inline-start"), STYLE_LONGHAND("scroll-margin-inline-end") } },
	{ "scroll-margin-block", 19, STYLE_KIND_TWO, STYLE_FAMILY_SCROLL_MARGIN, 2, { STYLE_LONGHAND("scroll-margin-block-start"), STYLE_LONGHAND("scroll-margin-block-end") } },
	{ "scroll-padding-inline", 21, STYLE_KIND_TWO, STYLE_FAMILY_SCROLL_PADDING, 2, { STYLE_LONGHAND("scroll-padding-inline-start"), STYLE_LONGHAND("scroll-padding-inline-end") } },
	{ "scroll-padding-block", 20, STYLE_KIND_TWO, STYLE_FAMILY_SCROLL_PADDING, 2, { STYLE_LONGHAND("scroll-padding-block-start"), STYLE_LONGHAND("scroll-padding-block-end") } },
	{ "border-inline-width", 19, STYLE_KIND_TWO, STYLE_FAMILY_BORDER, 2, { STYLE_LONGHAND("border-inline-start-width"), STYLE_LONGHAND("border-inline-end-width") } },
	{ "border-block-width", 18, STYLE_KIND_TWO, STYLE_FAMILY_BORDER, 2, { STYLE_LONGHAND("border-block-start-width"), STYLE_LONGHAND("border-block-end-width") } },
	{ "border-inline-style", 19, STYLE_KIND_TWO, STYLE_FAMILY_BORDER, 2, { STYLE_LONGHAND("border-inline-start-style"), STYLE_LONGHAND("border-inline-end-style") } },
	{ "border-block-style", 18, STYLE_KIND_TWO, STYLE_FAMILY_BORDER, 2, { STYLE_LONGHAND("border-block-start-style"), STYLE_LONGHAND("border-block-end-style") } },
	{ "border-inline-color", 19, STYLE_KIND_TWO, STYLE_FAMILY_BORDER, 2, { STYLE_LONGHAND("border-inline-start-color"), STYLE_LONGHAND("border-inline-end-color") } },
	{ "border-block-color", 18, STYLE_KIND_TWO, STYLE_FAMILY_BORDER, 2, { STYLE_LONGHAND("border-block-start-color"), STYLE_LONGHAND("border-block-end-color") } },
	{ "overflow", 8, STYLE_KIND_TWO, STYLE_FAMILY_OVERFLOW, 2, { STYLE_LONGHAND("overflow-x"), STYLE_LONGHAND("overflow-y") } },
	{ "overscroll-behavior", 19, STYLE_KIND_TWO, STYLE_FAMILY_OVERSCROLL, 2, { STYLE_LONGHAND("overscroll-behavior-x"), STYLE_LONGHAND("overscroll-behavior-y") } },
	{ "gap", 3, STYLE_KIND_TWO, STYLE_FAMILY_GAP, 2, { STYLE_LONGHAND("row-gap"), STYLE_LONGHAND("column-gap") } },
	{ "grid", 4, STYLE_KIND_GRID, STYLE_FAMILY_GRID, 6, {
	    STYLE_LONGHAND("grid-template-rows"), STYLE_LONGHAND("grid-template-columns"), STYLE_LONGHAND("grid-template-areas"),
	    STYLE_LONGHAND("grid-auto-flow"), STYLE_LONGHAND("grid-auto-columns"), STYLE_LONGHAND("grid-auto-rows") } },
	{ "grid-area", 9, STYLE_KIND_GRID_AREA, STYLE_FAMILY_GRID, 4, {
	    STYLE_LONGHAND("grid-row-start"), STYLE_LONGHAND("grid-column-start"), STYLE_LONGHAND("grid-row-end"), STYLE_LONGHAND("grid-column-end") } },
	{ "grid-template", 13, STYLE_KIND_GRID_TEMPLATE, STYLE_FAMILY_GRID, 3, {
	    STYLE_LONGHAND("grid-template-rows"), STYLE_LONGHAND("grid-template-columns"), STYLE_LONGHAND("grid-template-areas") } },
	{ "grid-row", 8, STYLE_KIND_GRID_LINE, STYLE_FAMILY_GRID, 2, { STYLE_LONGHAND("grid-row-start"), STYLE_LONGHAND("grid-row-end") } },
	{ "grid-column", 11, STYLE_KIND_GRID_LINE, STYLE_FAMILY_GRID, 2, { STYLE_LONGHAND("grid-column-start"), STYLE_LONGHAND("grid-column-end") } },
	{ "border-radius", 13, STYLE_KIND_RADIUS, STYLE_FAMILY_BORDER, 4, {
	    STYLE_LONGHAND("border-top-left-radius"), STYLE_LONGHAND("border-top-right-radius"),
	    STYLE_LONGHAND("border-bottom-right-radius"), STYLE_LONGHAND("border-bottom-left-radius") } },
	{ "text-decoration", 15, STYLE_KIND_DECORATION, STYLE_FAMILY_DECORATION, 4, {
	    STYLE_LONGHAND("text-decoration-line"), STYLE_LONGHAND("text-decoration-thickness"),
	    STYLE_LONGHAND("text-decoration-style"), STYLE_LONGHAND("text-decoration-color") } },
	{ "text-emphasis", 13, STYLE_KIND_EMPHASIS, STYLE_FAMILY_EMPHASIS, 2, {
	    STYLE_LONGHAND("text-emphasis-style"), STYLE_LONGHAND("text-emphasis-color") } },
	{ "text-wrap", 9, STYLE_KIND_TEXT_WRAP, STYLE_FAMILY_WRAP, 2, { STYLE_LONGHAND("text-wrap-mode"), STYLE_LONGHAND("text-wrap-style") } },
	{ "white-space", 11, STYLE_KIND_WHITE_SPACE, STYLE_FAMILY_WRAP, 2, { STYLE_LONGHAND("white-space-collapse"), STYLE_LONGHAND("text-wrap-mode") } },
	{ "text-box", 8, STYLE_KIND_TEXT_BOX, STYLE_FAMILY_TEXT_BOX, 2, { STYLE_LONGHAND("text-box-trim"), STYLE_LONGHAND("text-box-edge") } },
	{ "flex", 4, STYLE_KIND_FLEX, STYLE_FAMILY_FLEX, 3, { STYLE_LONGHAND("flex-grow"), STYLE_LONGHAND("flex-shrink"), STYLE_LONGHAND("flex-basis") } },
	{ "flex-flow", 9, STYLE_KIND_FLEX_FLOW, STYLE_FAMILY_FLEX, 2, { STYLE_LONGHAND("flex-direction"), STYLE_LONGHAND("flex-wrap") } },
	{ "place-content", 13, STYLE_KIND_PLACE_CONTENT, STYLE_FAMILY_ALIGN, 2, { STYLE_LONGHAND("align-content"), STYLE_LONGHAND("justify-content") } },
	{ "place-items", 11, STYLE_KIND_PLACE, STYLE_FAMILY_ALIGN, 2, { STYLE_LONGHAND("align-items"), STYLE_LONGHAND("justify-items") } },
	{ "place-self", 10, STYLE_KIND_PLACE, STYLE_FAMILY_ALIGN, 2, { STYLE_LONGHAND("align-self"), STYLE_LONGHAND("justify-self") } },
	{ "columns", 7, STYLE_KIND_COLUMNS, STYLE_FAMILY_COLUMNS, 2, { STYLE_LONGHAND("column-width"), STYLE_LONGHAND("column-count") } },
	{ "list-style", 10, STYLE_KIND_LIST, STYLE_FAMILY_LIST, 3, { STYLE_LONGHAND("list-style-position"), STYLE_LONGHAND("list-style-image"), STYLE_LONGHAND("list-style-type") } },
	{ "position-try", 12, STYLE_KIND_POSITION_TRY, STYLE_FAMILY_POSITION_TRY, 2, { STYLE_LONGHAND("position-try-order"), STYLE_LONGHAND("position-try-fallbacks") } },
	{ "offset", 6, STYLE_KIND_OFFSET, STYLE_FAMILY_OFFSET, 5, {
	    STYLE_LONGHAND("offset-position"), STYLE_LONGHAND("offset-path"), STYLE_LONGHAND("offset-distance"),
	    STYLE_LONGHAND("offset-rotate"), STYLE_LONGHAND("offset-anchor") } },
	{ "container", 9, STYLE_KIND_CONTAINER, STYLE_FAMILY_CONTAINER, 2, {
	    STYLE_LONGHAND("container-name"), STYLE_LONGHAND("container-type") } },
	{ "scroll-timeline", 15, STYLE_KIND_TIMELINE, STYLE_FAMILY_TIMELINE, 2, {
	    STYLE_LONGHAND("scroll-timeline-name"), STYLE_LONGHAND("scroll-timeline-axis") } },
	{ "view-timeline", 13, STYLE_KIND_TIMELINE, STYLE_FAMILY_TIMELINE, 3, {
	    STYLE_LONGHAND("view-timeline-name"), STYLE_LONGHAND("view-timeline-axis"), STYLE_LONGHAND("view-timeline-inset") } },
	{ "animation-range", 15, STYLE_KIND_TIMELINE, STYLE_FAMILY_TIMELINE, 2, {
	    STYLE_LONGHAND("animation-range-start"), STYLE_LONGHAND("animation-range-end") } },
};

#define STYLE_EXPANSION_COUNT	(sizeof(style_expansions) / sizeof(style_expansions[0]))

/* A part of a shorthand's value as a longhand takes it: characters of the value, or a word of its own. */
struct style_piece {
	const uint16_t *units;
	size_t length;
	const uint16_t *units2;	/* characters that follow after a space (a corner's vertical radius), or NULL */
	size_t length2;
	const char *literal;
};

/* The strings of a split: a name and a value for each longhand. */
#define STYLE_SPLIT_STRINGS	(STYLE_SPLIT_MAX * 2U)

/*
 * The strings a shorthand's value is split into, each longhand's name (an
 * atom) and then its value (a string that is never moved).  The function
 * that has it as a variable fills it with VM_VALUE_EMPTY and pins it whole.
 */
struct style_split {
	vm_value strings[STYLE_SPLIT_STRINGS];
};

struct style_view;

/* The sharing out and the putting together of text-emphasis. */
static int style_plan_emphasis(const struct style_piece *part, size_t count, struct style_piece *out);
static int style_join_emphasis(const struct style_view *part, struct wb_units *out, size_t base, int *ok, int *omitted);
static int style_plan_container(const uint16_t *units, size_t length, struct style_piece *out);
static int style_plan_wrap(unsigned kind, const struct style_piece *part, size_t count, struct style_piece *out);
static int style_join_wrap(unsigned kind, const struct style_view *part, struct wb_units *out, size_t base, int *ok, int *omitted);
static int style_plan_text_box(const struct style_piece *part, size_t count, struct style_piece *out);
static int style_join_text_box(const struct style_view *part, struct wb_units *out, size_t base, int *ok, int *omitted);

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
	if (name->length < 3U || name->length > 22U || (name->flags & VM_STRING_WIDE) != 0)
		return NULL;
	bytes = vm_string_latin1(name);
	if (bytes[0] != 'b' && bytes[0] != 'm' && bytes[0] != 'p' && bytes[0] != 'i' && bytes[0] != 'o' && bytes[0] != 'g' &&
	    bytes[0] != 'f' && bytes[0] != 't' && bytes[0] != 'c' && bytes[0] != 'l' && bytes[0] != 's' && bytes[0] != 'w' &&
	    bytes[0] != 'a' && bytes[0] != 'v')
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
	if (length < 3U || length > 29U || (name->flags & VM_STRING_WIDE) != 0)
		return STYLE_FAMILY_NONE;
	bytes = vm_string_latin1(name);
	switch (bytes[0]) {
	case 'a':
		if (STYLE_BYTES_START(bytes, length, "animation-range-"))
			return STYLE_FAMILY_TIMELINE;
		return STYLE_BYTES_START(bytes, length, "align-") ? STYLE_FAMILY_ALIGN : STYLE_FAMILY_NONE;
	case 'b':
		if (STYLE_BYTES_START(bytes, length, "border-"))
			return STYLE_FAMILY_BORDER;
		return STYLE_BYTES_ARE(bytes, length, "bottom") ? STYLE_FAMILY_INSET : STYLE_FAMILY_NONE;
	case 'c':
		if (STYLE_BYTES_START(bytes, length, "column-rule-"))
			return STYLE_FAMILY_COLUMN_RULE;
		if (STYLE_BYTES_ARE(bytes, length, "contain-intrinsic-width") || STYLE_BYTES_ARE(bytes, length, "contain-intrinsic-height"))
			return STYLE_FAMILY_INTRINSIC;
		if (STYLE_BYTES_ARE(bytes, length, "column-gap"))
			return STYLE_FAMILY_GAP;
		if (STYLE_BYTES_ARE(bytes, length, "column-width") || STYLE_BYTES_ARE(bytes, length, "column-count"))
			return STYLE_FAMILY_COLUMNS;
		if (STYLE_BYTES_ARE(bytes, length, "container-name") || STYLE_BYTES_ARE(bytes, length, "container-type"))
			return STYLE_FAMILY_CONTAINER;
		return STYLE_FAMILY_NONE;
	case 'f':
		return STYLE_BYTES_START(bytes, length, "flex-") ? STYLE_FAMILY_FLEX : STYLE_FAMILY_NONE;
	case 'g':
		return STYLE_BYTES_START(bytes, length, "grid-") ? STYLE_FAMILY_GRID : STYLE_FAMILY_NONE;
	case 'i':
		return STYLE_BYTES_START(bytes, length, "inset-") ? STYLE_FAMILY_INSET : STYLE_FAMILY_NONE;
	case 'j':
		return STYLE_BYTES_START(bytes, length, "justify-") ? STYLE_FAMILY_ALIGN : STYLE_FAMILY_NONE;
	case 'l':
		if (STYLE_BYTES_ARE(bytes, length, "left"))
			return STYLE_FAMILY_INSET;
		return STYLE_BYTES_START(bytes, length, "list-style-") ? STYLE_FAMILY_LIST : STYLE_FAMILY_NONE;
	case 'm':
		return STYLE_BYTES_START(bytes, length, "margin-") ? STYLE_FAMILY_MARGIN : STYLE_FAMILY_NONE;
	case 'o':
		if (STYLE_BYTES_START(bytes, length, "offset-"))
			return STYLE_FAMILY_OFFSET;
		if (STYLE_BYTES_START(bytes, length, "outline-"))
			return STYLE_FAMILY_OUTLINE;
		if (STYLE_BYTES_START(bytes, length, "overscroll-behavior-"))
			return STYLE_FAMILY_OVERSCROLL;
		return STYLE_BYTES_START(bytes, length, "overflow-") ? STYLE_FAMILY_OVERFLOW : STYLE_FAMILY_NONE;
	case 'p':
		if (STYLE_BYTES_START(bytes, length, "padding-"))
			return STYLE_FAMILY_PADDING;
		return STYLE_BYTES_START(bytes, length, "position-try-") ? STYLE_FAMILY_POSITION_TRY : STYLE_FAMILY_NONE;
	case 'r':
		if (STYLE_BYTES_ARE(bytes, length, "right"))
			return STYLE_FAMILY_INSET;
		return STYLE_BYTES_ARE(bytes, length, "row-gap") ? STYLE_FAMILY_GAP : STYLE_FAMILY_NONE;
	case 's':
		if (STYLE_BYTES_START(bytes, length, "scroll-margin-"))
			return STYLE_FAMILY_SCROLL_MARGIN;
		if (STYLE_BYTES_START(bytes, length, "scroll-timeline-"))
			return STYLE_FAMILY_TIMELINE;
		return STYLE_BYTES_START(bytes, length, "scroll-padding-") ? STYLE_FAMILY_SCROLL_PADDING : STYLE_FAMILY_NONE;
	case 't':
		if (STYLE_BYTES_ARE(bytes, length, "top"))
			return STYLE_FAMILY_INSET;
		if (STYLE_BYTES_ARE(bytes, length, "text-emphasis-style") || STYLE_BYTES_ARE(bytes, length, "text-emphasis-color"))
			return STYLE_FAMILY_EMPHASIS;
		if (STYLE_BYTES_ARE(bytes, length, "text-wrap-mode") || STYLE_BYTES_ARE(bytes, length, "text-wrap-style"))
			return STYLE_FAMILY_WRAP;
		if (STYLE_BYTES_ARE(bytes, length, "text-box-trim") || STYLE_BYTES_ARE(bytes, length, "text-box-edge"))
			return STYLE_FAMILY_TEXT_BOX;
		return STYLE_BYTES_START(bytes, length, "text-decoration-") ? STYLE_FAMILY_DECORATION : STYLE_FAMILY_NONE;
	case 'v':
		return STYLE_BYTES_START(bytes, length, "view-timeline-") ? STYLE_FAMILY_TIMELINE : STYLE_FAMILY_NONE;
	case 'w':
		return STYLE_BYTES_ARE(bytes, length, "white-space-collapse") ? STYLE_FAMILY_WRAP : STYLE_FAMILY_NONE;
	default:
		return STYLE_FAMILY_NONE;
	}
}

/* Tells which family a shorthand's longhands are of. */
static uint8_t
style_expansion_family(
	const struct style_expansion *expansion)
{
	return expansion->family;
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

/*
 * The shorthands read whole as one declaration (not split into their
 * longhands) and the properties each sets.
 */
static const char *const style_font_longhands[] = {
	"font-style", "font-variant", "font-variant-ligatures", "font-variant-caps", "font-variant-numeric",
	"font-variant-east-asian", "font-variant-alternates", "font-variant-position", "font-variant-emoji",
	"font-weight", "font-stretch", "font-size", "line-height", "font-family", "font-optical-sizing",
	"font-size-adjust", "font-kerning", "font-feature-settings", "font-variation-settings",
	"font-language-override", NULL
};
static const char *const style_background_longhands[] = {
	"background-image", "background-position-x", "background-position-y", "background-size", "background-repeat",
	"background-attachment", "background-origin", "background-clip", "background-color", NULL
};
static const char *const style_background_position_longhands[] = { "background-position-x", "background-position-y", NULL };
static const char *const style_transition_longhands[] = {
	"transition-property", "transition-duration", "transition-timing-function", "transition-delay", "transition-behavior", NULL
};
static const char *const style_animation_longhands[] = {
	"animation-duration", "animation-timing-function", "animation-delay", "animation-iteration-count", "animation-direction",
	"animation-fill-mode", "animation-play-state", "animation-name", "animation-timeline", "animation-range-start",
	"animation-range-end", NULL
};
static const char *const style_mask_longhands[] = {
	"mask-image", "-webkit-mask-position-x", "-webkit-mask-position-y", "mask-size", "mask-repeat", "mask-origin",
	"mask-clip", "mask-composite", "mask-mode", NULL
};
static const char *const style_mask_position_longhands[] = { "-webkit-mask-position-x", "-webkit-mask-position-y", NULL };
static const char *const style_border_image_longhands[] = {
	"border-image-source", "border-image-slice", "border-image-width", "border-image-outset", "border-image-repeat", NULL
};
static const char *const style_text_stroke_longhands[] = { "-webkit-text-stroke-width", "-webkit-text-stroke-color", NULL };
static const char *const style_border_spacing_longhands[] = {
	"-webkit-border-horizontal-spacing", "-webkit-border-vertical-spacing", NULL
};

struct style_whole {
	const char *name;
	const char *const *longhands;
};

static const struct style_whole style_wholes[] = {
	{ "font", style_font_longhands },
	{ "background", style_background_longhands },
	{ "background-position", style_background_position_longhands },
	{ "transition", style_transition_longhands },
	{ "animation", style_animation_longhands },
	{ "mask", style_mask_longhands },
	{ "mask-position", style_mask_position_longhands },
	{ "border-image", style_border_image_longhands },
	{ "-webkit-text-stroke", style_text_stroke_longhands },
	{ "border-spacing", style_border_spacing_longhands },
};

/* Finds the shorthand read whole that a name is, or NULL for another property. */
static const struct style_whole *
style_whole_of(
	const struct vm_string *name)
{
	size_t index;

	if (name->length < 4U || name->length > 19U || (name->flags & VM_STRING_WIDE) != 0)
		return NULL;
	for (index = 0; index < sizeof(style_wholes) / sizeof(style_wholes[0]); index++) {
		if (vm_string_equal_ascii(name, style_wholes[index].name))
			return &style_wholes[index];
	}
	return NULL;
}

/* Tells whether a shorthand read whole sets a property (one of its longhands or smaller shorthands). */
static int
style_whole_covers(
	const struct vm_string *shorthand,
	const struct vm_string *name)
{
	const struct style_expansion *expansion;
	const struct style_whole *whole;
	const struct style_whole *inner;
	unsigned at;
	unsigned in;

	if (vm_string_equal_ascii(shorthand, "all"))
		return style_all_covers(name);
	whole = style_whole_of(shorthand);
	if (whole == NULL) {
		expansion = style_expansion_of(shorthand);
		if (expansion == NULL)
			return 0;
		return style_expansion_member(expansion, name) >= 0 || style_expansion_covers(expansion, name);
	}
	for (at = 0; whole->longhands[at] != NULL; at++) {
		if (vm_string_equal_ascii(name, whole->longhands[at]))
			return 1;
	}

	/* A smaller shorthand all of whose longhands it sets. */
	inner = style_whole_of(name);
	if (inner == NULL || inner == whole)
		return 0;
	for (at = 0; inner->longhands[at] != NULL; at++) {
		for (in = 0; whole->longhands[in] != NULL; in++) {
			if (strcmp(inner->longhands[at], whole->longhands[in]) == 0)
				break;
		}
		if (whole->longhands[in] == NULL)
			return 0;
	}
	return 1;
}

/*
 * Tells whether an animation shorthand's value cannot stand for the
 * declarations: one of animation-timeline or the range is declared beside
 * it with another than its initial value.
 */
static int
style_animation_unwritable(
	const struct style_list *list,
	const struct vm_string *name)
{
	const struct vm_string *other;
	const struct vm_string *value;
	uint32_t index;

	/* Only the animation shorthand, while the timelines are known. */
	if (!css_timelines_enabled() || !vm_string_equal_ascii(name, "animation"))
		return 0;

	/* Each of the three longhands it cannot write. */
	for (index = 0; index < vm_object_of(list->names)->length; index++) {
		other = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index]);
		if (!vm_string_equal_ascii(other, "animation-timeline") && !vm_string_equal_ascii(other, "animation-range-start") &&
		    !vm_string_equal_ascii(other, "animation-range-end"))
			continue;
		value = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->values))[index]);
		if (!vm_string_equal_ascii(value, "auto") && !vm_string_equal_ascii(value, "normal") && !vm_string_equal_ascii(value, "initial"))
			return 1;
	}

	/* The shorthand says them all. */
	return 0;
}

/* Tells whether the all shorthand sets a property: each one the engine knows but itself, direction, unicode-bidi and the custom ones. */
static int
style_all_covers(
	const struct vm_string *name)
{
	const char *known;
	size_t index;

	if (vm_string_equal_ascii(name, "direction") || vm_string_equal_ascii(name, "unicode-bidi"))
		return 0;

	/* Neither all nor a custom property is among the names of the engine's table. */
	for (index = 0;; index++) {
		known = css_property_name(index);
		if (known == NULL)
			return 0;
		if (vm_string_equal_ascii(name, known))
			return 1;
	}
}

/*
 * Makes room for a shorthand kept whole: the first declaration it covers
 * becomes its own (when it has none) and the others it covers go.
 * *changed is 1 when any did.
 */
static int
style_take_covered(
	struct vm_realm *realm,
	struct style_list *list,
	struct vm_string *name,
	int *changed)
{
	const struct vm_string *other;
	uint32_t index;
	int present;
	int status;

	*changed = 0;
	present = style_find(list, name, &index);
	index = 0;
	while (index < vm_object_of(list->names)->length) {
		other = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index]);
		if (!style_whole_covers(name, other)) {
			index++;
			continue;
		}
		*changed = 1;
		if (!present) {
			vm_write(realm->heap, vm_object_of(list->names), &vm_object_elements(vm_object_of(list->names))[index], vm_value_cell(name));
			present = 1;
			index++;
			continue;
		}
		status = style_list_remove_at(realm, list, index);
		if (status != 0)
			return status;
	}
	return 0;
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
 * is one more than the limit for a value with more components.  A slash
 * outside them is a component of its own when slash is set.
 */
static size_t
style_units_parts(
	const uint16_t *units,
	size_t length,
	size_t limit,
	size_t *starts,
	size_t *ends,
	int slash)
{
	size_t count;
	size_t at;
	size_t depth;
	size_t digits;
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
			} else if (unit == '\\') {
				/* Skip a CSS escape (hex digits plus optional whitespace, or one escaped character). */
				at++;
				for (digits = 0; digits < 6U && at < length; digits++, at++) {
					unit = units[at];
					if (!((unit >= '0' && unit <= '9') ||
					      ((unit | 0x20U) >= 'a' && (unit | 0x20U) <= 'f')))
						break;
				}
				if (digits == 0U) {
					if (at < length)
						at++;
				} else if (at + 1U < length && units[at] == '\r' && units[at + 1U] == '\n') {
					at += 2U;
				} else if (at < length && style_is_space(units[at])) {
					at++;
				}
				continue;
			} else if (slash && depth == 0 && unit == '/') {
				if (at == starts[count])
					at++;
				break;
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

/* Tells whether a kind of shorthand takes the value cut in one component for each longhand it reads back (the sides of a box and the like). */
static int
style_kind_single(
	unsigned kind)
{
	return kind <= STYLE_KIND_TWO;
}

/* Tells whether a kind of shorthand has its value shared out by the style engine's own grammar. */
static int
style_kind_engine(
	unsigned kind)
{
	return kind == STYLE_KIND_FLEX || kind == STYLE_KIND_FLEX_FLOW || kind == STYLE_KIND_GRID_LINE ||
	    kind == STYLE_KIND_GRID_AREA || kind == STYLE_KIND_GRID_TEMPLATE || kind == STYLE_KIND_GRID ||
	    kind == STYLE_KIND_POSITION_TRY || kind == STYLE_KIND_OFFSET || kind == STYLE_KIND_TIMELINE;
}

/* Makes a piece of the characters of components from the first to the last (the spaces between them as they are). */
static void
style_piece_span(
	struct style_piece *piece,
	const struct style_piece *first,
	const struct style_piece *last)
{
	piece->units = first->units;
	piece->length = (size_t)(last->units + last->length - first->units);
	piece->units2 = NULL;
	piece->length2 = 0;
	piece->literal = NULL;
}

/* Makes a piece of a word of its own. */
static void
style_piece_word(
	struct style_piece *piece,
	const char *word)
{
	piece->units = NULL;
	piece->length = 0;
	piece->units2 = NULL;
	piece->length2 = 0;
	piece->literal = word;
}

/* Tells whether a component is a line of text-decoration-line. */
static int
style_decoration_is_line(
	const struct style_piece *part)
{
	return style_units_is(part->units, part->length, "none") || style_units_is(part->units, part->length, "underline") ||
	    style_units_is(part->units, part->length, "overline") || style_units_is(part->units, part->length, "line-through") ||
	    style_units_is(part->units, part->length, "blink") || style_units_is(part->units, part->length, "spelling-error") ||
	    style_units_is(part->units, part->length, "grammar-error");
}

/* Tells whether a component is a style of text-decoration-style. */
static int
style_decoration_is_style(
	const struct style_piece *part)
{
	return style_units_is(part->units, part->length, "solid") || style_units_is(part->units, part->length, "double") ||
	    style_units_is(part->units, part->length, "dotted") || style_units_is(part->units, part->length, "dashed") ||
	    style_units_is(part->units, part->length, "wavy");
}

/* Tells whether a component is a thickness of text-decoration-thickness. */
static int
style_decoration_is_thickness(
	const struct style_piece *part)
{
	if (style_units_is(part->units, part->length, "auto") || style_units_is(part->units, part->length, "from-font"))
		return 1;
	if ((part->units[0] >= '0' && part->units[0] <= '9') || part->units[0] == '.' || part->units[0] == '+' || part->units[0] == '-')
		return 1;
	return style_units_starts(part->units, part->length, "calc(") || style_units_starts(part->units, part->length, "min(") ||
	    style_units_starts(part->units, part->length, "max(") || style_units_starts(part->units, part->length, "clamp(");
}

/* Shares out text-decoration: a line (the lines in a row), a thickness, a style and a color, each at most once and in any order. */
static int
style_plan_decoration(
	const struct style_piece *part,
	size_t count,
	struct style_piece *out)
{
	size_t first;
	size_t last;
	size_t at;
	int have[3];

	first = count;
	last = count;
	have[0] = 0;
	have[1] = 0;
	have[2] = 0;
	style_piece_word(&out[0], "initial");
	style_piece_word(&out[1], "initial");
	style_piece_word(&out[2], "initial");
	style_piece_word(&out[3], "initial");
	for (at = 0; at < count; at++) {
		if (style_decoration_is_line(&part[at])) {
			/* The lines are in a row. */
			if (first != count && last + 1U != at)
				return 0;
			if (first == count)
				first = at;
			last = at;
			continue;
		}
		if (style_decoration_is_style(&part[at])) {
			if (have[1])
				return 0;
			have[1] = 1;
			out[2] = part[at];
		} else if (style_decoration_is_thickness(&part[at])) {
			if (have[0])
				return 0;
			have[0] = 1;
			out[1] = part[at];
		} else {
			if (have[2])
				return 0;
			have[2] = 1;
			out[3] = part[at];
		}
	}
	if (first != count)
		style_piece_span(&out[0], &part[first], &part[last]);
	return 1;
}

/* Shares out a container shorthand value into container-name and container-type. */
static int
style_plan_container(
	const uint16_t *units,
	size_t length,
	struct style_piece *out)
{
	size_t index;
	size_t slash;
	int slashes;
	size_t name_start;
	size_t name_end;
	size_t type_start;
	size_t type_end;

	/* Finds a single slash separating container-name from container-type. */
	slash = length;
	slashes = 0;
	for (index = 0; index < length; index++) {
		if (units[index] == '/') {
			slash = index;
			slashes++;
		}
	}
	if (slashes > 1)
		return 0;

	/* Trims the container-name portion before the slash (or the entire value). */
	name_start = 0;
	name_end = slash;
	while (name_start < name_end && style_is_space(units[name_start]))
		name_start++;
	while (name_end > name_start && style_is_space(units[name_end - 1U]))
		name_end--;
	if (name_start == name_end)
		return 0;

	/* Records container-name. */
	out[0].units = units + name_start;
	out[0].length = name_end - name_start;
	out[0].units2 = NULL;
	out[0].length2 = 0;
	out[0].literal = NULL;

	/* Without a slash, container-type defaults to normal. */
	if (slashes == 0) {
		out[1].units = NULL;
		out[1].length = 0;
		out[1].units2 = NULL;
		out[1].length2 = 0;
		out[1].literal = "normal";
		return 1;
	}

	/* Trims the container-type portion after the slash. */
	type_start = slash + 1U;
	type_end = length;
	while (type_start < type_end && style_is_space(units[type_start]))
		type_start++;
	while (type_end > type_start && style_is_space(units[type_end - 1U]))
		type_end--;
	if (type_start == type_end)
		return 0;

	/* Records container-type. */
	out[1].units = units + type_start;
	out[1].length = type_end - type_start;
	out[1].units2 = NULL;
	out[1].length2 = 0;
	out[1].literal = NULL;
	return 1;
}

/* Shares out text-emphasis: a style (a string, or its words in a row) and a color, each at most once and in either order. */
static int
style_plan_emphasis(
	const struct style_piece *part,
	size_t count,
	struct style_piece *out)
{
	static const char *const words[] = {
		"none", "filled", "open", "dot", "circle", "double-circle", "triangle", "sesame", NULL
	};
	size_t first;
	size_t last;
	size_t at;
	size_t word;
	int style;
	int color;

	first = count;
	last = count;
	color = 0;
	style_piece_word(&out[0], "initial");
	style_piece_word(&out[1], "initial");
	for (at = 0; at < count; at++) {
		/* A component of the style: a string or one of its words. */
		style = part[at].units[0] == '"' || part[at].units[0] == '\'';
		for (word = 0; !style && words[word] != NULL; word++)
			style = style_units_is(part[at].units, part[at].length, words[word]);
		if (style) {
			if (first != count && last + 1U != at)
				return 0;
			if (first == count)
				first = at;
			last = at;
			continue;
		}

		/* Anything else is the color. */
		if (color)
			return 0;
		color = 1;
		out[1] = part[at];
	}
	if (first != count)
		style_piece_span(&out[0], &part[first], &part[last]);
	return 1;
}

/*
 * Shares out text-wrap (a mode and a style) or white-space (an older word,
 * or a collapse and a mode), each side at most once and in either order.
 */
static int
style_plan_wrap(
	unsigned kind,
	const struct style_piece *part,
	size_t count,
	struct style_piece *out)
{
	static const struct {
		const char *word;
		const char *collapse;
		const char *mode;
	} older[] = {
		{ "normal", "collapse", "wrap" }, { "pre", "preserve", "nowrap" }, { "nowrap", "collapse", "nowrap" },
		{ "pre-wrap", "preserve", "wrap" }, { "pre-line", "preserve-breaks", "wrap" }, { NULL, NULL, NULL }
	};
	static const char *const collapses[] = { "collapse", "preserve", "preserve-breaks", "break-spaces", NULL };
	static const char *const styles[] = { "auto", "balance", "stable", "pretty", NULL };
	const char *const *others;
	size_t at;
	size_t word;
	int mode;
	int found;
	int mode_seen;
	int other_seen;

	if (count == 0 || count > 2U)
		return 0;

	/* An older word of white-space stands for both parts. */
	if (kind == STYLE_KIND_WHITE_SPACE && count == 1) {
		for (word = 0; older[word].word != NULL; word++) {
			found = style_units_is(part[0].units, part[0].length, older[word].word);
			if (found) {
				style_piece_word(&out[0], older[word].collapse);
				style_piece_word(&out[1], older[word].mode);
				return 1;
			}
		}
	}

	/* The sides not written: white-space takes their initial words, text-wrap the initial keyword. */
	mode = 0;
	others = styles;
	if (kind == STYLE_KIND_WHITE_SPACE) {
		mode = 1;
		others = collapses;
		style_piece_word(&out[0], "collapse");
		style_piece_word(&out[1], "wrap");
	} else {
		style_piece_word(&out[0], "initial");
		style_piece_word(&out[1], "initial");
	}

	/* Each word to its side: the mode's place, or the other one. */
	mode_seen = 0;
	other_seen = 0;
	for (at = 0; at < count; at++) {
		found = style_units_is(part[at].units, part[at].length, "wrap") ||
		    style_units_is(part[at].units, part[at].length, "nowrap");
		if (found) {
			if (mode_seen)
				return 0;
			mode_seen = 1;
			out[mode] = part[at];
			continue;
		}
		for (word = 0; others[word] != NULL; word++) {
			found = style_units_is(part[at].units, part[at].length, others[word]);
			if (found)
				break;
		}
		if (!found || other_seen)
			return 0;
		other_seen = 1;
		out[1 - mode] = part[at];
	}
	return 1;
}

/*
 * Shares out text-box: normal, or a trim at either end and the words of an
 * edge.  A trim alone leaves the edge auto, and an edge alone trims both.
 */
static int
style_plan_text_box(
	const struct style_piece *part,
	size_t count,
	struct style_piece *out)
{
	static const char *const trims[] = { "none", "trim-start", "trim-end", "trim-both", NULL };
	size_t first;
	size_t words;
	size_t at;
	int found;
	int over;
	int under;

	if (count == 0 || count > 3U)
		return 0;

	/* normal is nothing trimmed and an auto edge. */
	found = 0;
	if (count == 1U)
		found = style_units_is(part[0].units, part[0].length, "normal");
	if (found) {
		style_piece_word(&out[0], "none");
		style_piece_word(&out[1], "auto");
		return 1;
	}

	/* The trim may stand first or last; the other words are the edge. */
	first = 0;
	words = count;
	style_piece_word(&out[0], "trim-both");
	for (at = 0; trims[at] != NULL; at++) {
		found = style_units_is(part[0].units, part[0].length, trims[at]);
		if (found) {
			out[0] = part[0];
			first = 1;
			words--;
			break;
		}
		found = count > 1U && style_units_is(part[count - 1U].units, part[count - 1U].length, trims[at]);
		if (found) {
			out[0] = part[count - 1U];
			words--;
			break;
		}
	}

	/* No word left is an auto edge. */
	if (words == 0) {
		style_piece_word(&out[1], "auto");
		return 1;
	}

	/* One word is auto or text, and two are a metric over the text and one under it. */
	if (words == 1U) {
		found = style_units_is(part[first].units, part[first].length, "auto") ||
		    style_units_is(part[first].units, part[first].length, "text");
	} else if (words == 2U) {
		over = style_units_is(part[first].units, part[first].length, "text") ||
		    style_units_is(part[first].units, part[first].length, "cap") ||
		    style_units_is(part[first].units, part[first].length, "ex");
		under = style_units_is(part[first + 1U].units, part[first + 1U].length, "text") ||
		    style_units_is(part[first + 1U].units, part[first + 1U].length, "alphabetic");
		found = over && under;
	} else {
		found = 0;
	}
	if (!found)
		return 0;

	/* Succeeded: the edge is the run of its words. */
	style_piece_span(&out[1], &part[first], &part[first + words - 1U]);
	return 1;
}

/* Tells how many components a value of place-* starts with that are one position (two when it has a keyword before). */
static size_t
style_place_words(
	const struct style_piece *part)
{
	if (style_units_is(part->units, part->length, "safe") || style_units_is(part->units, part->length, "unsafe") ||
	    style_units_is(part->units, part->length, "first") || style_units_is(part->units, part->length, "last") ||
	    style_units_is(part->units, part->length, "legacy"))
		return 2;
	return 1;
}

/* Makes the piece of a position of one or two components ("first baseline" is "baseline"). */
static void
style_place_piece(
	struct style_piece *piece,
	const struct style_piece *part,
	size_t words)
{
	if (words == 2U && style_units_is(part[0].units, part[0].length, "first") &&
	    style_units_is(part[1].units, part[1].length, "baseline")) {
		style_piece_word(piece, "baseline");
		return;
	}
	style_piece_span(piece, &part[0], &part[words - 1U]);
}

/* Shares out place-content, place-items and place-self: the align position, then the justify one (as the align one when left out). */
static int
style_plan_place(
	unsigned kind,
	const struct style_piece *part,
	size_t count,
	struct style_piece *out)
{
	size_t align;
	size_t rest;
	int baseline;

	align = style_place_words(&part[0]);
	if (align > count || count - align > 2U)
		return 0;
	rest = count - align;
	style_place_piece(&out[0], part, align);
	if (rest != 0U) {
		if (rest == 2U && style_place_words(&part[align]) != 2U)
			return 0;
		style_place_piece(&out[1], part + align, rest);
		return 1;
	}

	/* The content distribution has a fallback for a baseline position, the others take it as it is. */
	baseline = out[0].literal != NULL ? strcmp(out[0].literal, "baseline") == 0 :
	    style_units_is(out[0].units, out[0].length, "baseline");
	if (kind == STYLE_KIND_PLACE_CONTENT && baseline)
		style_piece_word(&out[1], "start");
	else
		out[1] = out[0];
	return 1;
}

/* Shares out border-radius: the horizontal radii, then after a slash the vertical ones, each of one to four as the sides of a box. */
static int
style_plan_radius(
	const struct style_piece *part,
	size_t count,
	struct style_piece *out)
{
	const struct style_piece *across[4];
	const struct style_piece *down[4];
	size_t slash;
	size_t horizontal;
	size_t vertical;
	size_t at;
	int split;

	/* The components before the slash and after it. */
	slash = count;
	for (at = 0; at < count; at++) {
		if (part[at].length == 1U && part[at].units[0] == '/') {
			if (slash != count)
				return 0;
			slash = at;
		}
	}
	horizontal = slash;
	vertical = slash == count ? 0U : count - slash - 1U;
	if (horizontal == 0U || horizontal > 4U || (slash != count && (vertical == 0U || vertical > 4U)))
		return 0;

	/* Each corner, as the sides of a box. */
	across[0] = &part[0];
	across[1] = horizontal >= 2U ? &part[1] : across[0];
	across[2] = horizontal >= 3U ? &part[2] : across[0];
	across[3] = horizontal == 4U ? &part[3] : across[1];
	split = slash != count;
	if (split) {
		down[0] = &part[slash + 1U];
		down[1] = vertical >= 2U ? &part[slash + 2U] : down[0];
		down[2] = vertical >= 3U ? &part[slash + 3U] : down[0];
		down[3] = vertical == 4U ? &part[slash + 4U] : down[1];
	}
	for (at = 0; at < 4U; at++) {
		out[at] = *across[at];
		out[at].units2 = NULL;
		out[at].length2 = 0;
		out[at].literal = NULL;

		/* The vertical radius is written when it is not the horizontal one. */
		if (!split || (down[at]->length == across[at]->length &&
		    memcmp(down[at]->units, across[at]->units, across[at]->length * sizeof(uint16_t)) == 0))
			continue;
		out[at].units2 = down[at]->units;
		out[at].length2 = down[at]->length;
	}
	return 1;
}

/* Tells whether a component is a count of columns: digits only. */
static int
style_columns_is_count(
	const struct style_piece *part)
{
	size_t at;

	at = 0;
	if (part->units[0] == '+')
		at = 1;
	if (at == part->length)
		return 0;
	for (; at < part->length; at++) {
		if (part->units[at] < '0' || part->units[at] > '9')
			return 0;
	}
	return 1;
}

/* Shares out columns: a width and a count in either order, each of them auto when left out (auto takes the place the other leaves). */
static int
style_plan_columns(
	const struct style_piece *part,
	size_t count,
	struct style_piece *out)
{
	size_t at;
	size_t slot;
	int automatic[2];
	int placed[2];

	if (count > 2U)
		return 0;
	style_piece_word(&out[0], "auto");
	style_piece_word(&out[1], "auto");
	placed[0] = 0;
	placed[1] = 0;
	for (at = 0; at < count; at++) {
		if (style_units_wide(part[at].units, part[at].length))
			return 0;
		automatic[at] = style_units_is(part[at].units, part[at].length, "auto");
		if (automatic[at])
			continue;
		slot = style_columns_is_count(&part[at]) ? 1U : 0U;
		if (placed[slot])
			return 0;
		placed[slot] = 1;
		out[slot] = part[at];
	}
	return 1;
}

/* Shares out contain-intrinsic-size: one or two sizes, each of them a component or auto and the one after it (one is both). */
static int
style_plan_intrinsic(
	const struct style_piece *part,
	size_t count,
	struct style_piece *out)
{
	struct style_piece group[2];
	size_t at;
	size_t groups;

	groups = 0;
	for (at = 0; at < count; at++) {
		if (groups == 2U || style_units_wide(part[at].units, part[at].length))
			return 0;
		group[groups] = part[at];
		if (style_units_is(part[at].units, part[at].length, "auto")) {
			if (at + 1U >= count)
				return 0;
			style_piece_span(&group[groups], &part[at], &part[at + 1U]);
			at++;
		}
		groups++;
	}
	if (groups == 0U)
		return 0;
	out[0] = group[0];
	out[1] = groups == 2U ? group[1] : group[0];
	return 1;
}

/*
 * Shares out list-style: a position, an image and a type, each of them
 * initial when left out; none stands for the image or the type not otherwise
 * given, both when neither is.
 */
static int
style_plan_list(
	const struct style_piece *part,
	size_t count,
	struct style_piece *out)
{
	size_t at;
	size_t slot;
	size_t nones;
	size_t none_at[2];
	int placed[3];
	int image;

	if (count > 3U)
		return 0;
	for (slot = 0; slot < 3U; slot++) {
		style_piece_word(&out[slot], "initial");
		placed[slot] = 0;
	}

	/* The position, the image and the type; none waits for the others. */
	nones = 0;
	for (at = 0; at < count; at++) {
		if (style_units_wide(part[at].units, part[at].length))
			return 0;
		if (style_units_is(part[at].units, part[at].length, "none")) {
			if (nones >= 2U)
				return 0;
			none_at[nones] = at;
			nones++;
			continue;
		}
		image = style_list_style_is_image(part[at].units, part[at].length);
		slot = image ? 1U : 2U;
		if (style_units_is(part[at].units, part[at].length, "inside") ||
		    style_units_is(part[at].units, part[at].length, "outside"))
			slot = 0U;
		if (placed[slot])
			return 0;
		placed[slot] = 1;
		out[slot] = part[at];
	}

	/* One none with neither given names both. */
	if (nones == 1U && !placed[1] && !placed[2]) {
		out[1] = part[none_at[0]];
		out[2] = part[none_at[0]];
		return 1;
	}

	/* Each none takes the image, then the type. */
	for (at = 0; at < nones; at++) {
		slot = placed[1] ? 2U : 1U;
		if (placed[slot])
			return 0;
		placed[slot] = 1;
		out[slot] = part[none_at[at]];
	}
	return 1;
}

/*
 * Plans how a shorthand's value is shared among its longhands (for those
 * the characters of the value are cut for).  It tells whether the value
 * can be split: not when it has var() and the like, has too many or two of
 * one kind of component.
 */
static int
style_expand_plan(
	const struct style_expansion *expansion,
	const uint16_t *units,
	size_t length,
	struct style_piece *out)
{
	static const char *const defaults[3] = { "medium", "none", "currentcolor" };
	size_t starts[STYLE_PARTS_WIDE];
	size_t ends[STYLE_PARTS_WIDE];
	struct style_piece found[3];
	struct style_piece part[STYLE_PARTS_WIDE];
	size_t count;
	size_t limit;
	size_t at;
	unsigned sides;
	unsigned side;
	unsigned slot;
	int outline;
	int kind;

	/* A value that is empty or made at run time stays whole. */
	if (length == 0 || style_units_dynamic(units, length))
		return 0;
	limit = style_kind_single(expansion->kind) ? STYLE_PARTS_MAX : STYLE_PARTS_WIDE;
	count = style_units_parts(units, length, limit, starts, ends, expansion->kind == STYLE_KIND_RADIUS);
	if (count == 0 || count > limit)
		return 0;
	for (at = 0; at < count; at++) {
		part[at].units = units + starts[at];
		part[at].length = ends[at] - starts[at];
		part[at].units2 = NULL;
		part[at].length2 = 0;
		part[at].literal = NULL;
	}

	/* A CSS-wide keyword is every longhand's. */
	if (count == 1 && style_units_wide(units + starts[0], ends[0] - starts[0])) {
		for (at = 0; at < expansion->count; at++)
			out[at] = part[0];
		return 1;
	}

	/* Container splits on an optional slash into container-name and container-type. */
	if (expansion->kind == STYLE_KIND_CONTAINER)
		return style_plan_container(units, length, out);

	/* The shorthands whose values are cut by the style engine are not planned here. */
	if (style_kind_engine(expansion->kind))
		return 0;

	/* The shorthands that have a way of their own to share the value out. */
	if (expansion->kind == STYLE_KIND_DECORATION)
		return style_plan_decoration(part, count, out);
	if (expansion->kind == STYLE_KIND_EMPHASIS)
		return style_plan_emphasis(part, count, out);
	if (expansion->kind == STYLE_KIND_TEXT_WRAP || expansion->kind == STYLE_KIND_WHITE_SPACE)
		return style_plan_wrap(expansion->kind, part, count, out);
	if (expansion->kind == STYLE_KIND_TEXT_BOX)
		return style_plan_text_box(part, count, out);
	if (expansion->kind == STYLE_KIND_PLACE_CONTENT || expansion->kind == STYLE_KIND_PLACE)
		return style_plan_place(expansion->kind, part, count, out);
	if (expansion->kind == STYLE_KIND_RADIUS)
		return style_plan_radius(part, count, out);
	if (expansion->kind == STYLE_KIND_COLUMNS)
		return style_plan_columns(part, count, out);
	if (expansion->kind == STYLE_KIND_LIST)
		return style_plan_list(part, count, out);
	if (expansion->kind == STYLE_KIND_INTRINSIC)
		return style_plan_intrinsic(part, count, out);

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
		found[slot].units2 = NULL;
		found[slot].length2 = 0;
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

/* The name of a split's longhand. */
static struct vm_string *
style_split_name(
	const struct style_split *split,
	unsigned at)
{
	return (struct vm_string *)vm_value_as_cell(split->strings[at * 2U]);
}

/* The value of a split's longhand, which stays where it is for as long as the split is pinned. */
static struct vm_string *
style_split_value(
	const struct style_split *split,
	unsigned at)
{
	return (struct vm_string *)vm_value_as_cell(split->strings[at * 2U + 1U]);
}

/* Makes the string a piece of a shorthand's value gives a longhand, which is never moved (NULL when there is no room for it). */
static struct vm_string *
style_piece_string(
	struct vm_realm *realm,
	const struct style_piece *piece)
{
	static const uint16_t space = ' ';
	struct vm_string *string;
	struct wb_units text;
	int status;

	/* A word of its own, or characters of the value. */
	if (piece->literal != NULL)
		return vm_string_fixed_latin1(realm->heap, (const unsigned char *)piece->literal, strlen(piece->literal));
	if (piece->length2 == 0U)
		return vm_string_fixed_units(realm->heap, piece->units, piece->length);

	/* Two runs of characters with a space between them. */
	wb_units_init(&text);
	status = wb_units_append(&text, piece->units, piece->length);
	if (status == 0)
		status = wb_units_append(&text, &space, 1);
	if (status == 0)
		status = wb_units_append(&text, piece->units2, piece->length2);
	string = NULL;
	if (status == 0)
		string = vm_string_fixed_units(realm->heap, text.data, text.length);
	wb_units_release(&text);
	return string;
}

/* Tells whether every longhand of a split is a declaration the engine reads (*ok). */
static int
style_split_check(
	struct vm_realm *realm,
	const struct style_expansion *expansion,
	const struct style_split *split,
	int *ok)
{
	unsigned at;
	int valid;
	int status;

	*ok = 0;
	for (at = 0; at < expansion->count; at++) {
		status = style_valid(realm, style_split_name(split, at), style_split_value(split, at), 0, &valid);
		if (status != 0)
			return status;
		if (!valid)
			return 0;
	}

	/* Succeeded: the split is made. */
	*ok = 1;
	return 0;
}

static struct style_memo *style_memo_of(struct vm_realm *realm);
static uint32_t style_join_key(const struct style_expansion *expansion, struct vm_string *const *values, uint16_t *key, size_t *length);
static int style_split_shared(struct vm_realm *realm, const struct style_expansion *expansion, const struct vm_string *value, struct style_split *split, int *ok);

/* Makes a split from what the window remembers of a value's longhands. */
static int
style_split_remembered(
	struct vm_realm *realm,
	const struct style_expansion *expansion,
	const struct style_split_entry *entry,
	struct style_split *split,
	int *ok)
{
	struct vm_string *atom;
	struct vm_string *string;
	size_t used;
	size_t length;
	unsigned at;

	/* A value the engine's grammar does not share out stays whole. */
	if (entry->result == 0)
		return 0;

	/* Each longhand's name and value: the value's length, then its characters. */
	used = 0;
	for (at = 0; at < expansion->count; at++) {
		atom = vm_atom_from_ascii(realm->heap, expansion->longhands[at].name);
		if (atom == NULL)
			break;
		split->strings[at * 2U] = vm_value_cell(atom);
		length = entry->text[used++];
		string = vm_string_fixed_units(realm->heap, entry->text + used, length);
		if (string == NULL)
			break;
		split->strings[at * 2U + 1U] = vm_value_cell(string);
		used += length;
	}
	if (at < expansion->count)
		return ENOMEM;

	/* Succeeded: the split is made. */
	*ok = 1;
	return 0;
}

/* Remembers how the style engine shared out a value, when its longhands' values are short enough. */
static void
style_split_remember(
	const struct style_expansion *expansion,
	const struct style_split *split,
	int ok,
	struct style_split_entry *entry,
	const uint16_t *units,
	size_t length)
{
	struct vm_string *values[STYLE_SPLIT_MAX];
	size_t text_length;
	unsigned at;

	text_length = 0;
	if (ok) {
		for (at = 0; at < expansion->count; at++)
			values[at] = style_split_value(split, at);
		(void)style_join_key(expansion, values, entry->text, &text_length);
		if (text_length == 0) {
			/* Too long: the entry's text is no longer what its key had. */
			entry->key_length = 0;
			return;
		}
	}
	entry->key_length = (uint16_t)length;
	entry->row = (uint8_t)(expansion - style_expansions);
	entry->result = (uint8_t)(ok != 0);
	memcpy(entry->key, units, length * sizeof(uint16_t));
}

/*
 * Splits a value that the style engine's own grammar shares out (flex,
 * the grid shorthands and position-try); units are the value's
 * characters.  *ok is 0 as style_split_make's.  The answer depends on the
 * characters alone, so the window keeps it.
 */
static int
style_split_engine(
	struct vm_realm *realm,
	const struct style_expansion *expansion,
	const struct vm_string *value,
	const uint16_t *units,
	size_t length,
	struct style_split *split,
	int *ok)
{
	struct style_split_entry *entry;
	struct style_memo *memo;
	uint32_t hash;
	size_t place;
	int status;

	/* What the window remembers of this value. */
	*ok = 0;
	entry = NULL;
	memo = style_memo_of(realm);
	if (memo != NULL && length <= STYLE_SPLIT_KEY_UNITS) {
		hash = 2166136261U;
		for (place = 0; place < length; place++)
			hash = (hash ^ units[place]) * 16777619U;
		hash ^= (uint32_t)(expansion - style_expansions) * 2654435761U;
		entry = &memo->splits[hash & (STYLE_SPLIT_ENTRIES - 1U)];
		if (entry->key_length == length && entry->row == (uint8_t)(expansion - style_expansions) &&
		    memcmp(entry->key, units, length * sizeof(uint16_t)) == 0)
			return style_split_remembered(realm, expansion, entry, split, ok);
	}

	/* The engine's answer, remembered unless the split failed. */
	status = style_split_shared(realm, expansion, value, split, ok);
	if (status == 0 && entry != NULL)
		style_split_remember(expansion, split, *ok, entry, units, length);
	return status;
}

/* Splits a value as the style engine's own grammar shares it out.  *ok is 0 as style_split_make's. */
static int
style_split_shared(
	struct vm_realm *realm,
	const struct style_expansion *expansion,
	const struct vm_string *value,
	struct style_split *split,
	int *ok)
{
	struct wb_units canonical;
	struct wb_units parts[3];
	struct wb_units out;
	const char *const *longhands;
	struct vm_string *shorthand;
	struct vm_string *atom;
	struct vm_string *string;
	struct vm_cell *shorthand_root;
	unsigned at;
	unsigned index;
	int found;
	int status;

	/* The shorthand's name as the style engine's helpers take it, kept alive. */
	*ok = 0;
	shorthand = vm_atom_from_ascii(realm->heap, expansion->name);
	if (shorthand == NULL)
		return ENOMEM;
	shorthand_root = &shorthand->cell;
	status = vm_heap_add_root(realm->heap, &shorthand_root);
	if (status != 0)
		return status;

	/* The parts of a flex value are all found at once. */
	wb_units_init(&canonical);
	wb_units_init(&out);
	for (index = 0; index < 3U; index++)
		wb_units_init(&parts[index]);
	longhands = NULL;
	found = 1;
	status = 0;
	if (expansion->kind == STYLE_KIND_FLEX || expansion->kind == STYLE_KIND_FLEX_FLOW) {
		longhands = css_flex_shorthand_longhands(shorthand);
		status = css_flex_shorthand_parts(shorthand, value, &canonical, parts, &found);
	}

	/* Each longhand's name and value. */
	for (at = 0; at < expansion->count && status == 0 && found; at++) {
		atom = vm_atom_from_ascii(realm->heap, expansion->longhands[at].name);
		if (atom == NULL) {
			status = ENOMEM;
			break;
		}
		split->strings[at * 2U] = vm_value_cell(atom);
		out.length = 0;
		if (longhands != NULL) {
			for (index = 0; longhands[index] != NULL; index++) {
				if (strcmp(longhands[index], expansion->longhands[at].name) == 0)
					break;
			}
			if (longhands[index] == NULL) {
				found = 0;
				break;
			}
			string = vm_string_fixed_units(realm->heap, parts[index].data, parts[index].length);
		} else {
			if (expansion->kind == STYLE_KIND_POSITION_TRY)
				status = css_anchor_shorthand_part(realm->heap, value, expansion->longhands[at].name, &out, &found);
			else if (expansion->kind == STYLE_KIND_OFFSET)
				status = css_offset_shorthand_part(realm->heap, value, expansion->longhands[at].name, &out, &found);
			else if (expansion->kind == STYLE_KIND_TIMELINE)
				status = css_timeline_shorthand_part(realm->heap, shorthand, value, expansion->longhands[at].name, &out, &found);
			else
				status = css_grid_shorthand_part(realm->heap, shorthand, value, expansion->longhands[at].name, &out, &found);
			if (status != 0 || !found)
				break;
			string = vm_string_fixed_units(realm->heap, out.data, out.length);
		}
		if (string == NULL) {
			status = ENOMEM;
			break;
		}
		split->strings[at * 2U + 1U] = vm_value_cell(string);
	}
	wb_units_release(&canonical);
	wb_units_release(&out);
	for (index = 0; index < 3U; index++)
		wb_units_release(&parts[index]);
	vm_heap_remove_root(realm->heap, &shorthand_root);

	/* A value the engine's grammar does not share out stays whole. */
	if (status != 0 || !found)
		return status;
	return style_split_check(realm, expansion, split, ok);
}

/*
 * Splits a shorthand's value into the strings its longhands take, in a split
 * its owner has pinned.  *ok is 0 (and what is in the split means nothing)
 * when the value stays whole: it cannot be split, or a longhand would not
 * read back.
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
	int status;

	/* The value's characters. */
	*ok = 0;
	wb_units_init(&source);
	status = vm_string_append_units(value, &source);
	if (status != 0) {
		wb_units_release(&source);
		return status;
	}

	/* A value that is empty or made at run time stays whole, and the style engine shares out what it has a grammar for. */
	if (source.length == 0U || style_units_dynamic(source.data, source.length)) {
		wb_units_release(&source);
		return 0;
	}
	if (style_kind_engine(expansion->kind) && !style_units_wide(source.data, source.length)) {
		status = style_split_engine(realm, expansion, value, source.data, source.length, split, ok);
		wb_units_release(&source);
		return status;
	}

	/* The plan. */
	if (!style_expand_plan(expansion, source.data, source.length, pieces)) {
		wb_units_release(&source);
		return 0;
	}

	/* Each longhand's name and value. */
	for (at = 0; at < expansion->count; at++) {
		atom = vm_atom_from_ascii(realm->heap, expansion->longhands[at].name);
		if (atom == NULL)
			break;
		split->strings[at * 2U] = vm_value_cell(atom);
		string = style_piece_string(realm, &pieces[at]);
		if (string == NULL)
			break;
		split->strings[at * 2U + 1U] = vm_value_cell(string);
	}
	wb_units_release(&source);
	if (at < expansion->count)
		return ENOMEM;

	/* Every one must be a declaration the engine reads, or the value stays whole. */
	return style_split_check(realm, expansion, split, ok);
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

/* Tells whether a run of characters is a word, ignoring the case of ASCII letters. */
static int
style_view_is(
	const struct style_view *view,
	const char *word)
{
	return style_units_is(view->data, view->length, word);
}

/* Words the join writes (a slash, and none). */
static const uint16_t style_slash_unit = '/';
static const struct style_view style_slash_view = { &style_slash_unit, 1U };
static const uint16_t style_none_units[4] = { 'n', 'o', 'n', 'e' };
static const struct style_view style_none_view = { style_none_units, 4U };

/* Appends the four sides of a box in the shortest form. */
static int
style_append_four(
	struct wb_units *out,
	size_t base,
	const struct style_view part[4])
{
	int status;

	status = style_append_part(out, base, &part[0]);
	if (status == 0 && !style_view_same(&part[1], &part[3])) {
		status = style_append_part(out, base, &part[1]);
		if (status == 0)
			status = style_append_part(out, base, &part[2]);
		if (status == 0)
			status = style_append_part(out, base, &part[3]);
	} else if (status == 0 && !style_view_same(&part[0], &part[2])) {
		status = style_append_part(out, base, &part[1]);
		if (status == 0)
			status = style_append_part(out, base, &part[2]);
	} else if (status == 0 && !style_view_same(&part[0], &part[1])) {
		status = style_append_part(out, base, &part[1]);
	}
	return status;
}

/* Tells whether a grid line is a custom identifier alone (not auto, span, a number or a CSS-wide keyword). */
static int
style_view_ident(
	const struct style_view *view)
{
	size_t starts[1];
	size_t ends[1];
	uint16_t first;
	uint16_t next;

	if (style_units_parts(view->data, view->length, 1, starts, ends, 0) != 1U)
		return 0;

	first = view->data[0];
	if ((first >= '0' && first <= '9') || first == '.' || first == '+')
		return 0;

	/* A minus starts a number only before a digit or a point (-a and --a are identifiers). */
	if (first == '-') {
		next = view->length > 1U ? view->data[1] : 0;
		if (next == 0 || (next >= '0' && next <= '9') || next == '.')
			return 0;
	}

	return !style_view_is(view, "auto") && !style_view_is(view, "span") && !style_units_wide(view->data, view->length);
}

/* Tells whether a run of characters has an escape (whose words the join cannot tell apart). */
static int
style_view_has_escape(
	const struct style_view *view)
{
	size_t at;

	for (at = 0; at < view->length; at++) {
		if (view->data[at] == '\\')
			return 1;
	}

	return 0;
}

/*
 * Tells whether a grid line is the one a line implies when it is left out
 * after another: the same identifier, or auto.  A line after an escaped
 * one is left out only when both have the exact same identifier text.
 */
static int
style_line_implied(
	const struct style_view *line,
	const struct style_view *other)
{
	int has_escape;
	int is_ident;
	int same;

	/* Escaped lines are omitted only when both sides are the exact same identifier. */
	has_escape = style_view_has_escape(other);
	if (has_escape) {
		is_ident = style_view_ident(other);
		if (!is_ident)
			return 0;

		same = style_view_same(line, other);
		return same;
	}

	/* Otherwise a custom identifier implies itself, and anything else implies auto. */
	is_ident = style_view_ident(other);
	if (is_ident) {
		same = style_view_same(line, other);
		return same;
	}

	/* Succeeded: reports whether the omitted line is auto. */
	same = style_view_is(line, "auto");
	return same;
}

/* Tells whether a grid line is exactly what a line implies when it is left out after another. */
static int
style_line_implied_exactly(
	const struct style_view *line,
	const struct style_view *other)
{
	if (style_view_ident(other))
		return style_view_same(line, other);
	return style_view_is_exactly(line, "auto");
}

/* Puts the longhands of grid-area together: the lines from the row start, each after a slash, from the end not left out. */
static int
style_join_area(
	const struct style_view *part,
	struct wb_units *out,
	size_t base,
	int *ok,
	int *omitted)
{
	unsigned keep;
	unsigned at;
	int status;

	/* The column end is left out when the column start implies it, then the row end by the row start, then the column start. */
	keep = 4;
	if (style_line_implied(&part[3], &part[1])) {
		keep = 3;
		if (style_line_implied(&part[2], &part[0])) {
			keep = 2;
			if (style_line_implied(&part[1], &part[0]))
				keep = 1;
		}
	}
	status = 0;
	for (at = 0; at < keep && status == 0; at++) {
		if (at != 0U)
			status = style_append_part(out, base, &style_slash_view);
		if (status == 0)
			status = style_append_part(out, base, &part[at]);
	}
	if (keep < 4U && !style_line_implied_exactly(&part[3], &part[1]))
		*omitted = 1;
	if (keep < 3U && !style_line_implied_exactly(&part[2], &part[0]))
		*omitted = 1;
	if (keep < 2U && !style_line_implied_exactly(&part[1], &part[0]))
		*omitted = 1;
	*ok = status == 0;
	return status;
}

/* How many rows of areas grid-template is put together from. */
#define STYLE_AREAS_MAX		32U

static int style_template_next(const struct style_view *view, size_t *at, size_t *start, size_t *end, int *is_bracket);
static int style_template_has_unjoinable(const struct style_view *view);
static int style_append_brackets(struct wb_units *out, size_t base, const struct wb_units *names);

/*
 * Reads the next bracket group or track size component from a template axis.
 * Returns 1 when a component is read, 0 at end of input, or -1 on an unclosed bracket.
 */
static int
style_template_next(
	const struct style_view *view,
	size_t *at,
	size_t *start,
	size_t *end,
	int *is_bracket)
{
	size_t pos;
	size_t inner_start;
	size_t inner_end;
	size_t depth;
	uint16_t quote;
	uint16_t unit;

	/* Skips whitespace before the next component. */
	pos = *at;
	while (pos < view->length && style_is_space(view->data[pos]))
		pos++;
	if (pos >= view->length) {
		*at = pos;
		return 0;
	}

	/* Reads a bracketed line-name group and trims inner whitespace. */
	if (view->data[pos] == '[') {
		pos++;
		inner_start = pos;
		while (pos < view->length && view->data[pos] != ']') {
			if (view->data[pos] == '\\' && pos + 1U < view->length)
				pos++;
			pos++;
		}
		if (pos >= view->length)
			return -1;

		inner_end = pos;
		pos++;
		while (inner_start < inner_end && style_is_space(view->data[inner_start]))
			inner_start++;
		while (inner_end > inner_start && style_is_space(view->data[inner_end - 1U]))
			inner_end--;
		*at = pos;
		*start = inner_start;
		*end = inner_end;
		*is_bracket = 1;
		return 1;
	}

	/* Reads one top-level track component up to whitespace or a line-name bracket. */
	*start = pos;
	depth = 0;
	quote = 0;
	while (pos < view->length &&
	       (depth > 0 || quote != 0 || (!style_is_space(view->data[pos]) && view->data[pos] != '['))) {
		unit = view->data[pos];
		if (quote != 0) {
			if (unit == '\\' && pos + 1U < view->length)
				pos++;
			else if (unit == quote)
				quote = 0;
		} else if (unit == '"' || unit == '\'') {
			quote = unit;
		} else if (unit == '(' || unit == '[' || unit == '{') {
			depth++;
		} else if ((unit == ')' || unit == ']' || unit == '}') && depth > 0) {
			depth--;
		}
		pos++;
	}

	/* Succeeded: returns the track size slice. */
	*at = pos;
	*end = pos;
	*is_bracket = 0;
	return 1;
}

/* Tells whether a grid track list contains repeat(), subgrid, or an unclosed bracket outside line-name brackets. */
static int
style_template_has_unjoinable(
	const struct style_view *view)
{
	size_t at;
	size_t start;
	size_t end;
	int is_bracket;
	int step;
	int is_repeat;
	int is_subgrid;

	/* Walks each component of the track list outside brackets. */
	at = 0;
	for (;;) {
		step = style_template_next(view, &at, &start, &end, &is_bracket);
		if (step < 0)
			return 1;
		if (step == 0)
			break;
		if (is_bracket)
			continue;

		/* Rejects repeat() and subgrid because the area form of grid-template forbids them. */
		is_repeat = style_units_starts(view->data + start, end - start, "repeat(");
		if (is_repeat)
			return 1;

		is_subgrid = style_units_is(view->data + start, end - start, "subgrid");
		if (is_subgrid)
			return 1;
	}

	/* Succeeded: no unjoinable track keyword or syntax found. */
	return 0;
}

/* Appends accumulated line names wrapped in brackets as a shorthand component. */
static int
style_append_brackets(
	struct wb_units *out,
	size_t base,
	const struct wb_units *names)
{
	static const uint16_t space = ' ';
	static const uint16_t open_bracket = '[';
	static const uint16_t close_bracket = ']';
	int status;

	/* Separates from any earlier component in the shorthand output. */
	status = 0;
	if (out->length != base)
		status = wb_units_append(out, &space, 1U);

	/* Writes the opening bracket, the merged names, and the closing bracket. */
	if (status == 0)
		status = wb_units_append(out, &open_bracket, 1U);
	if (status == 0)
		status = wb_units_append(out, names->data, names->length);
	if (status == 0)
		status = wb_units_append(out, &close_bracket, 1U);

	/* Reports any allocation failure. */
	if (status != 0)
		return status;

	/* Succeeded: the bracketed names are appended. */
	return 0;
}

/*
 * Puts grid-template's rows, columns and areas together.  *ok is 0 when
 * they cannot be put together (the rows of tracks do not go with the
 * areas' strings).
 */
static int
style_join_template(
	const struct style_view *rows,
	const struct style_view *columns,
	const struct style_view *areas,
	struct wb_units *out,
	size_t base,
	int *ok,
	int *omitted)
{
	static const uint16_t space = ' ';
	size_t area_starts[STYLE_AREAS_MAX];
	size_t area_ends[STYLE_AREAS_MAX];
	struct style_view piece;
	struct wb_units names;
	size_t count;
	size_t index;
	size_t row_index;
	size_t at;
	size_t start;
	size_t end;
	int is_bracket;
	int step;
	int status;
	int is_none;
	int is_auto;
	int unjoinable;

	*ok = 0;
	status = 0;

	/* No areas: the rows and the columns. */
	is_none = style_view_is(areas, "none");
	if (is_none) {
		status = style_append_part(out, base, rows);
		if (status == 0 && !(style_view_is(rows, "none") && style_view_is(columns, "none"))) {
			status = style_append_part(out, base, &style_slash_view);
			if (status == 0)
				status = style_append_part(out, base, columns);
		}
		*ok = status == 0;
		return status;
	}

	/* Each string of the areas needs a matching explicit row track without repeat() or subgrid. */
	count = style_units_parts(areas->data, areas->length, STYLE_AREAS_MAX, area_starts, area_ends, 0);
	if (count == 0U || count > STYLE_AREAS_MAX)
		return 0;

	is_none = style_view_is(rows, "none");
	if (is_none)
		return 0;

	/* Verifies that every area component is a quoted string. */
	for (index = 0; index < count; index++) {
		if (areas->data[area_starts[index]] != '"' && areas->data[area_starts[index]] != '\'')
			return 0;
	}

	/* Rejects repeat() and subgrid in either axis because the areas form cannot express them. */
	unjoinable = style_template_has_unjoinable(columns);
	if (unjoinable)
		return 0;

	unjoinable = style_template_has_unjoinable(rows);
	if (unjoinable)
		return 0;

	/* Walks rows, merging adjacent line-name brackets before each area row and trailing names after the last. */
	wb_units_init(&names);
	row_index = 0;
	at = 0;
	while (status == 0) {
		step = style_template_next(rows, &at, &start, &end, &is_bracket);
		if (step < 0) {
			out->length = base;
			wb_units_release(&names);
			return 0;
		}
		if (step == 0)
			break;

		/* Merges non-empty bracketed line names into the pending name list. */
		if (is_bracket) {
			if (end > start) {
				if (names.length > 0U)
					status = wb_units_append(&names, &space, 1U);
				if (status == 0)
					status = wb_units_append(&names, rows->data + start, end - start);
			}
			continue;
		}

		/* Fails cleanly if rows has more tracks than areas has strings. */
		if (row_index >= count) {
			out->length = base;
			wb_units_release(&names);
			return 0;
		}

		/* Emits accumulated line names before the row's area string. */
		if (names.length > 0U) {
			status = style_append_brackets(out, base, &names);
			names.length = 0U;
			if (status != 0)
				break;
		}

		/* Emits the area row string, then the row track size unless it is auto. */
		piece.data = areas->data + area_starts[row_index];
		piece.length = area_ends[row_index] - area_starts[row_index];
		status = style_append_part(out, base, &piece);
		if (status != 0)
			break;

		piece.data = rows->data + start;
		piece.length = end - start;
		is_auto = style_view_is(&piece, "auto");
		if (!is_auto)
			status = style_append_part(out, base, &piece);
		else if (!style_view_is_exactly(&piece, "auto"))
			*omitted = 1;
		row_index++;
	}

	/* Fails cleanly when the row track count differs from the area string count. */
	if (status == 0 && row_index != count) {
		out->length = base;
		wb_units_release(&names);
		return 0;
	}

	/* Emits any trailing line names after the last row. */
	if (status == 0 && names.length > 0U)
		status = style_append_brackets(out, base, &names);
	wb_units_release(&names);

	/* Appends the columns after a slash unless they are none. */
	is_none = style_view_is(columns, "none");
	if (status == 0 && !is_none) {
		status = style_append_part(out, base, &style_slash_view);
		if (status == 0)
			status = style_append_part(out, base, columns);
	} else if (status == 0 && !style_view_is_exactly(columns, "none")) {
		*omitted = 1;
	}

	/* Resets partial output on allocation failure. */
	if (status != 0) {
		out->length = base;
		return status;
	}

	/* Succeeded: the grid-template shorthand is assembled. */
	*ok = 1;
	return 0;
}

/* Puts the longhands of grid together. */
static int
style_join_grid(
	const struct style_view *part,
	struct wb_units *out,
	size_t base,
	int *ok,
	int *omitted)
{
	static const uint16_t auto_flow_units[9] = { 'a', 'u', 't', 'o', '-', 'f', 'l', 'o', 'w' };
	static const uint16_t dense_units[5] = { 'd', 'e', 'n', 's', 'e' };
	static const struct style_view auto_flow = { auto_flow_units, 9U };
	static const struct style_view dense = { dense_units, 5U };
	const struct style_view *rows;
	const struct style_view *columns;
	const struct style_view *areas;
	const struct style_view *flow;
	const struct style_view *auto_columns;
	const struct style_view *auto_rows;
	int status;

	rows = &part[0];
	columns = &part[1];
	areas = &part[2];
	flow = &part[3];
	auto_columns = &part[4];
	auto_rows = &part[5];
	*ok = 0;

	/* The template alone, when the auto tracks are the initial ones. */
	if (style_view_is(flow, "row") && style_view_is(auto_rows, "auto") && style_view_is(auto_columns, "auto")) {
		if (!style_view_is_exactly(flow, "row") || !style_view_is_exactly(auto_rows, "auto") ||
		    !style_view_is_exactly(auto_columns, "auto"))
			*omitted = 1;
		return style_join_template(rows, columns, areas, out, base, ok, omitted);
	}

	/* Rows of auto tracks (the columns are the template's), or columns of them. */
	if (!style_view_is(areas, "none"))
		return 0;
	if (style_view_is(rows, "none") && style_view_is(auto_columns, "auto") &&
	    (style_view_is(flow, "row") || style_view_is(flow, "dense") || style_view_is(flow, "row dense"))) {
		status = style_append_part(out, base, &auto_flow);
		if (status == 0 && !style_view_is(flow, "row"))
			status = style_append_part(out, base, &dense);
		if (status == 0 && !style_view_is(auto_rows, "auto"))
			status = style_append_part(out, base, auto_rows);
		if (status == 0)
			status = style_append_part(out, base, &style_slash_view);
		if (status == 0)
			status = style_append_part(out, base, columns);
		if (!style_view_is_exactly(auto_columns, "auto") || !style_view_is_exactly(areas, "none") || !style_view_is_exactly(rows, "none"))
			*omitted = 1;
		*ok = status == 0;
		return status;
	}
	if (style_view_is(columns, "none") && style_view_is(auto_rows, "auto") &&
	    (style_view_is(flow, "column") || style_view_is(flow, "column dense"))) {
		status = style_append_part(out, base, rows);
		if (status == 0)
			status = style_append_part(out, base, &style_slash_view);
		if (status == 0)
			status = style_append_part(out, base, &auto_flow);
		if (status == 0 && !style_view_is(flow, "column"))
			status = style_append_part(out, base, &dense);
		if (status == 0 && !style_view_is(auto_columns, "auto"))
			status = style_append_part(out, base, auto_columns);
		if (!style_view_is_exactly(auto_rows, "auto") || !style_view_is_exactly(areas, "none") || !style_view_is_exactly(columns, "none"))
			*omitted = 1;
		*ok = status == 0;
		return status;
	}
	return 0;
}

/* Puts the longhands of text-decoration together (what is the initial value is left out unless nothing else is). */
static int
style_join_decoration(
	const struct style_view *part,
	struct wb_units *out,
	size_t base,
	int *ok,
	int *omitted)
{
	const struct style_view *line;
	const struct style_view *thickness;
	const struct style_view *style;
	const struct style_view *color;
	int write_thickness;
	int write_style;
	int write_color;
	int status;

	line = &part[0];
	thickness = &part[1];
	style = &part[2];
	color = &part[3];
	write_thickness = !style_view_is(thickness, "auto") && !style_view_is(thickness, "initial");
	write_style = !style_view_is(style, "solid") && !style_view_is(style, "initial");
	write_color = !style_view_is(color, "currentcolor") && !style_view_is(color, "initial");

	/* The line, unless it is none (or the initial one) and something else says what the decoration is. */
	status = 0;
	if (write_thickness || write_style || write_color) {
		if (!style_view_is(line, "none") && !style_view_is(line, "initial"))
			status = style_append_part(out, base, line);
		else if (!style_view_is_exactly(line, "initial"))
			*omitted = 1;
	} else if (style_view_is(line, "initial")) {
		status = style_append_part(out, base, &style_none_view);
		*omitted = 1;
	} else {
		status = style_append_part(out, base, line);
	}
	if (status == 0 && write_thickness)
		status = style_append_part(out, base, thickness);
	else if (!write_thickness && !style_view_is_exactly(thickness, "initial"))
		*omitted = 1;
	if (status == 0 && write_style)
		status = style_append_part(out, base, style);
	else if (!write_style && !style_view_is_exactly(style, "initial"))
		*omitted = 1;
	if (status == 0 && write_color)
		status = style_append_part(out, base, color);
	else if (!write_color && !style_view_is_exactly(color, "initial"))
		*omitted = 1;
	*ok = status == 0 && out->length != base;
	return status;
}

/* Puts the longhands of text-emphasis together (an initial color is left out, and so is a style of none beside a color). */
static int
style_join_emphasis(
	const struct style_view *part,
	struct wb_units *out,
	size_t base,
	int *ok,
	int *omitted)
{
	const struct style_view *style;
	const struct style_view *color;
	int write_style;
	int write_color;
	int status;

	style = &part[0];
	color = &part[1];
	write_color = !style_view_is(color, "currentcolor") && !style_view_is(color, "initial");
	write_style = !write_color || (!style_view_is(style, "none") && !style_view_is(style, "initial"));

	/* The style, none standing for the initial one when nothing else is written. */
	status = 0;
	if (write_style && style_view_is(style, "initial")) {
		status = style_append_part(out, base, &style_none_view);
		*omitted = 1;
	} else if (write_style) {
		status = style_append_part(out, base, style);
	} else if (!style_view_is_exactly(style, "initial")) {
		*omitted = 1;
	}

	/* The color. */
	if (status == 0 && write_color)
		status = style_append_part(out, base, color);
	else if (!write_color && !style_view_is_exactly(color, "initial"))
		*omitted = 1;
	*ok = status == 0 && out->length != base;
	return status;
}

/*
 * Puts the longhands of text-wrap or white-space together: text-wrap writes
 * the mode unless it is wrap beside a style, and the style unless it is auto;
 * white-space writes its older word for the pair when there is one.
 */
static int
style_join_wrap(
	unsigned kind,
	const struct style_view *part,
	struct wb_units *out,
	size_t base,
	int *ok,
	int *omitted)
{
	static const char *const collapses[] = { "preserve", "preserve-breaks", "break-spaces" };
	static const char *const wrapping[] = { "pre-wrap", "pre-line", "break-spaces" };
	static const char *const unwrapped[] = { "pre", "preserve-breaks nowrap", "break-spaces nowrap" };
	const struct style_view *mode;
	const struct style_view *style;
	const char *word;
	size_t at;
	int nowrap;
	int initial;
	int exactly;
	int same;
	int write_mode;
	int status;

	status = 0;
	if (kind == STYLE_KIND_WHITE_SPACE) {
		/* The collapse (initial is collapse) and whether the mode keeps lines from wrapping. */
		word = NULL;
		for (at = 0; at < 3U; at++) {
			same = style_view_is(&part[0], collapses[at]);
			if (same)
				break;
		}
		nowrap = style_view_is(&part[1], "nowrap");
		if (at < 3U) {
			word = wrapping[at];
			if (nowrap)
				word = unwrapped[at];
		} else {
			word = "normal";
			if (nowrap)
				word = "nowrap";
		}
		status = style_append_ascii(out, word);

		/* A word reads back as the initial words, not as initial. */
		exactly = style_view_is_exactly(&part[0], "initial") || style_view_is_exactly(&part[1], "initial");
		if (exactly)
			*omitted = 1;
		*ok = status == 0;
		return status;
	}

	/* text-wrap's mode and style. */
	mode = &part[0];
	style = &part[1];
	nowrap = style_view_is(mode, "nowrap");
	initial = style_view_is(style, "auto") || style_view_is(style, "initial");
	write_mode = nowrap || initial;

	/* The mode, wrap standing for the initial one. */
	if (write_mode) {
		word = "wrap";
		if (nowrap)
			word = "nowrap";
		status = style_append_ascii(out, word);

		/* The word wrap reads back as wrap, not as initial. */
		exactly = style_view_is_exactly(mode, "initial");
		if (exactly)
			*omitted = 1;
	} else {
		exactly = style_view_is_exactly(mode, "initial");
		if (!exactly)
			*omitted = 1;
	}

	/* The style, unless it is auto. */
	if (!initial && status == 0) {
		status = style_append_part(out, base, style);
	} else if (initial) {
		exactly = style_view_is_exactly(style, "initial");
		if (!exactly)
			*omitted = 1;
	}
	*ok = status == 0;
	return status;
}

/*
 * Puts the longhands of text-box together: normal when nothing is trimmed and
 * the edge is auto, the edge alone when it trims both, the trim alone when the
 * edge is auto, and else both.
 */
static int
style_join_text_box(
	const struct style_view *part,
	struct wb_units *out,
	size_t base,
	int *ok,
	int *omitted)
{
	int nothing;
	int automatic;
	int both;
	int write_trim;
	int exactly;
	int status;

	nothing = style_view_is(&part[0], "none") || style_view_is(&part[0], "initial");
	automatic = style_view_is(&part[1], "auto") || style_view_is(&part[1], "initial");
	both = style_view_is(&part[0], "trim-both");

	/* The words initial do not read back as initial. */
	exactly = style_view_is_exactly(&part[0], "initial") || style_view_is_exactly(&part[1], "initial");
	if (exactly)
		*omitted = 1;

	/* Neither side: the word normal. */
	if (nothing && automatic) {
		status = style_append_ascii(out, "normal");
		*ok = status == 0;
		return status;
	}

	/* The trim, unless both sides are trimmed and an edge is written. */
	status = 0;
	write_trim = !both || automatic;
	if (write_trim) {
		if (nothing)
			status = style_append_ascii(out, "none");
		else
			status = style_append_part(out, base, &part[0]);
	}

	/* The edge, unless it is auto. */
	if (!automatic && status == 0)
		status = style_append_part(out, base, &part[1]);
	*ok = status == 0;
	return status;
}

/* Puts the longhands of border-radius together: the horizontal radii, then the vertical ones after a slash when they are not the same. */
static int
style_join_radius(
	const struct style_view *part,
	struct wb_units *out,
	size_t base,
	int *ok,
	int *omitted)
{
	struct style_view across[4];
	struct style_view down[4];
	size_t starts[2];
	size_t ends[2];
	size_t count;
	unsigned at;
	int status;
	int vertical;

	/* Each corner has a horizontal radius and, when it has two components, a vertical one. */
	*ok = 0;
	vertical = 0;
	for (at = 0; at < 4U; at++) {
		count = style_units_parts(part[at].data, part[at].length, 2, starts, ends, 0);
		if (count == 0U || count > 2U)
			return 0;
		across[at].data = part[at].data + starts[0];
		across[at].length = ends[0] - starts[0];
		down[at] = across[at];
		if (count == 2U) {
			down[at].data = part[at].data + starts[1];
			down[at].length = ends[1] - starts[1];
			if (style_view_same(&across[at], &down[at]))
				*omitted = 1;
		}
		if (!style_view_same(&across[at], &down[at]))
			vertical = 1;
	}
	status = style_append_four(out, base, across);
	if (status == 0 && vertical) {
		status = style_append_part(out, base, &style_slash_view);
		if (status == 0)
			status = style_append_four(out, base, down);
	}
	*ok = status == 0;
	return status;
}

/*
 * Puts the longhands of offset together: the position unless it is normal; the path, with the distance unless it is
 * zero and the rotation unless it is auto, when any of the three is not initial; and after a slash the anchor unless it is
 * auto.  Nothing but initial values is normal.
 */
static int
style_join_offset(
	const struct style_view *part,
	struct wb_units *out,
	size_t base,
	int *ok,
	int *omitted)
{
	static const uint16_t normal_units[6] = { 'n', 'o', 'r', 'm', 'a', 'l' };
	static const struct style_view normal_view = { normal_units, 6U };
	int distance_initial;
	int rotate_initial;
	int status;

	status = 0;
	if (!style_view_is(&part[0], "normal"))
		status = style_append_part(out, base, &part[0]);
	else if (!style_view_is_exactly(&part[0], "normal"))
		*omitted = 1;
	distance_initial = style_view_is(&part[2], "0px") || style_view_is(&part[2], "0");
	rotate_initial = style_view_is(&part[3], "auto") || style_view_is(&part[3], "auto 0deg") ||
	    style_view_is(&part[3], "auto 0rad") || style_view_is(&part[3], "auto 0grad") ||
	    style_view_is(&part[3], "auto 0turn");
	if (status == 0 && (!style_view_is(&part[1], "none") || !distance_initial || !rotate_initial)) {
		status = style_append_part(out, base, &part[1]);
		if (status == 0 && !distance_initial)
			status = style_append_part(out, base, &part[2]);
		else if (!style_view_is_exactly(&part[2], "0px"))
			*omitted = 1;
		if (status == 0 && !rotate_initial)
			status = style_append_part(out, base, &part[3]);
		else if (!style_view_is_exactly(&part[3], "auto"))
			*omitted = 1;
	} else if (status == 0) {
		if (!style_view_is_exactly(&part[1], "none") || !style_view_is_exactly(&part[2], "0px") ||
		    !style_view_is_exactly(&part[3], "auto"))
			*omitted = 1;
	}
	if (status == 0 && !style_view_is(&part[4], "auto")) {
		if (out->length == base)
			status = style_append_part(out, base, &normal_view);
		if (status == 0)
			status = style_append_part(out, base, &style_slash_view);
		if (status == 0)
			status = style_append_part(out, base, &part[4]);
	} else if (status == 0 && !style_view_is_exactly(&part[4], "auto")) {
		*omitted = 1;
	}
	if (status == 0 && out->length == base)
		status = style_append_part(out, base, &normal_view);
	*ok = status == 0;
	return status;
}

/*
 * Puts the longhands of the shorthands whose values are of several
 * components (not a box's sides, a pair, a border or an outline) together,
 * appended to out.  *ok is 0 when they cannot be put together.
 */
static int
style_join_more(
	struct vm_heap *heap,
	const struct style_expansion *expansion,
	const struct style_view *part,
	struct wb_units *out,
	size_t base,
	int *ok,
	int *omitted)
{
	struct css_timeline_text texts[CSS_TIMELINE_LONGHANDS];
	size_t at;
	int both_none;
	int status;

	*ok = 0;
	status = 0;
	switch (expansion->kind) {
	case STYLE_KIND_FLEX:
		/* Always the three. */
		status = style_append_part(out, base, &part[0]);
		if (status == 0)
			status = style_append_part(out, base, &part[1]);
		if (status == 0)
			status = style_append_part(out, base, &part[2]);
		*ok = status == 0;
		break;
	case STYLE_KIND_FLEX_FLOW:
		/* The direction unless it is row and the wrap unless it is nowrap (one of them stays). */
		if (style_view_is(&part[1], "nowrap")) {
			status = style_append_part(out, base, &part[0]);
			if (!style_view_is_exactly(&part[1], "nowrap"))
				*omitted = 1;
		} else if (style_view_is(&part[0], "row")) {
			status = style_append_part(out, base, &part[1]);
			if (!style_view_is_exactly(&part[0], "row"))
				*omitted = 1;
		} else {
			status = style_append_part(out, base, &part[0]);
			if (status == 0)
				status = style_append_part(out, base, &part[1]);
		}
		*ok = status == 0;
		break;
	case STYLE_KIND_DECORATION:
		return style_join_decoration(part, out, base, ok, omitted);
	case STYLE_KIND_EMPHASIS:
		return style_join_emphasis(part, out, base, ok, omitted);
	case STYLE_KIND_TEXT_WRAP:
	case STYLE_KIND_WHITE_SPACE:
		return style_join_wrap(expansion->kind, part, out, base, ok, omitted);
	case STYLE_KIND_TEXT_BOX:
		return style_join_text_box(part, out, base, ok, omitted);
	case STYLE_KIND_CONTAINER:
		/* container-name, followed by / container-type unless container-type is normal. */
		status = style_append_part(out, base, &part[0]);
		if (status == 0 && !style_view_is(&part[1], "normal")) {
			status = style_append_part(out, base, &style_slash_view);
			if (status == 0)
				status = style_append_part(out, base, &part[1]);
		} else if (!style_view_is_exactly(&part[1], "normal")) {
			*omitted = 1;
		}
		*ok = status == 0;
		break;
	case STYLE_KIND_GRID_LINE:
		/* The end is left out when it is what the start implies. */
		status = style_append_part(out, base, &part[0]);
		if (status == 0 && !style_line_implied(&part[1], &part[0])) {
			status = style_append_part(out, base, &style_slash_view);
			if (status == 0)
				status = style_append_part(out, base, &part[1]);
		} else if (!style_line_implied_exactly(&part[1], &part[0])) {
			*omitted = 1;
		}
		*ok = status == 0;
		break;
	case STYLE_KIND_GRID_AREA:
		return style_join_area(part, out, base, ok, omitted);
	case STYLE_KIND_GRID_TEMPLATE:
		return style_join_template(&part[0], &part[1], &part[2], out, base, ok, omitted);
	case STYLE_KIND_GRID:
		return style_join_grid(part, out, base, ok, omitted);
	case STYLE_KIND_PLACE_CONTENT:
	case STYLE_KIND_PLACE:
		status = style_append_part(out, base, &part[0]);
		if (status == 0 && !style_view_same(&part[0], &part[1]))
			status = style_append_part(out, base, &part[1]);
		if (style_view_is(&part[0], "first baseline") || style_view_is(&part[1], "first baseline"))
			*omitted = 1;
		*ok = status == 0;
		break;
	case STYLE_KIND_RADIUS:
		return style_join_radius(part, out, base, ok, omitted);
	case STYLE_KIND_COLUMNS:
		/* A width and a count; auto stays when both are. */
		if (style_view_is(&part[0], "auto") && style_view_is(&part[1], "auto")) {
			status = style_append_part(out, base, &part[0]);
			if (!style_view_is_exactly(&part[1], "auto"))
				*omitted = 1;
		} else if (style_view_is(&part[0], "auto")) {
			status = style_append_part(out, base, &part[1]);
			if (!style_view_is_exactly(&part[0], "auto"))
				*omitted = 1;
		} else if (style_view_is(&part[1], "auto")) {
			status = style_append_part(out, base, &part[0]);
			if (!style_view_is_exactly(&part[1], "auto"))
				*omitted = 1;
		} else {
			status = style_append_part(out, base, &part[0]);
			if (status == 0)
				status = style_append_part(out, base, &part[1]);
		}
		*ok = status == 0;
		break;
	case STYLE_KIND_LIST:
		/* The position, the image and the type, each unless it is the initial one; none for both the image and the type once. */
		both_none = style_view_is(&part[1], "none") && style_view_is(&part[2], "none");
		for (at = 0; at < 3U && status == 0; at++) {
			if (at == 1U && both_none)
				continue;
			if (!style_view_is(&part[at], "initial"))
				status = style_append_part(out, base, &part[at]);
			else if (!style_view_is_exactly(&part[at], "initial"))
				*omitted = 1;
		}
		*ok = status == 0 && out->length != base;
		break;
	case STYLE_KIND_OFFSET:
		return style_join_offset(part, out, base, ok, omitted);
	case STYLE_KIND_INTRINSIC:
		/* The height unless it is the width's. */
		status = style_append_part(out, base, &part[0]);
		if (status == 0 && !style_view_same(&part[0], &part[1]))
			status = style_append_part(out, base, &part[1]);
		*ok = status == 0;
		break;
	case STYLE_KIND_TIMELINE:
		/* The longhands' lists, when they are as long as each other. */
		for (at = 0; at < expansion->count && at < CSS_TIMELINE_LONGHANDS; at++) {
			texts[at].units = part[at].data;
			texts[at].length = part[at].length;
		}
		status = css_timeline_join(heap, expansion->name, texts, expansion->count, out, ok);
		break;
	case STYLE_KIND_POSITION_TRY:
		/* The order unless it is normal. */
		if (!style_view_is(&part[0], "normal")) {
			status = style_append_part(out, base, &part[0]);
		} else if (!style_view_is_exactly(&part[0], "normal")) {
			*omitted = 1;
		}
		if (status == 0)
			status = style_append_part(out, base, &part[1]);
		*ok = status == 0;
		break;
	default:
		break;
	}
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
	struct vm_heap *heap,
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

	/* One component each (for the shorthands that take only so), and none made at run time (a value the same as an earlier one is looked at once, and says which it is: same[]). */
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
		if (style_kind_single(expansion->kind) && style_units_parts(part[at].data, part[at].length, 1, starts, ends, 0) != 1U)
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
		if (expansion->kind != STYLE_KIND_OUTLINE && expansion->kind != STYLE_KIND_DECORATION && expansion->kind != STYLE_KIND_LIST &&
		    expansion->kind != STYLE_KIND_EMPHASIS && expansion->kind != STYLE_KIND_TEXT_WRAP && expansion->kind != STYLE_KIND_WHITE_SPACE &&
		    expansion->kind != STYLE_KIND_TEXT_BOX)
			goto cleanup;
		for (at = 0; at < count; at++) {
			if (style_units_wide(part[at].data, part[at].length) && !style_units_is(part[at].data, part[at].length, "initial"))
				goto cleanup;
		}
	}

	/* The sides of a box in the shortest form. */
	if (expansion->kind == STYLE_KIND_FOUR) {
		status = style_append_four(out, base, part);
		*ok = status == 0;
		goto cleanup;
	}

	/* The shorthands of several components. */
	if (!style_kind_single(expansion->kind)) {
		status = style_join_more(heap, expansion, part, out, base, ok, omitted);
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
	status = style_expansion_join(realm->heap, expansion, values, out, base, ok, omitted, &check);
	if (status != 0)
		return status;
	valid = 1;
	if (*ok && check)
		status = style_valid_text(realm, out->data + start, out->length - start, 0, &valid);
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
	if (from != UINT32_MAX && families != NULL && from <= vm_object_of(list->names)->length &&
	    vm_object_of(list->names)->length - from >= expansion->count) {
		for (at = 0; at < expansion->count; at++) {
			if (families[from + at] != family)
				break;
			name = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[from + at]);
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
		for (index = 0; index < vm_object_of(list->names)->length && filled < expansion->count; index++) {
			if (families != NULL && families[index] != family)
				continue;
			name = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index]);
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
		priority = vm_to_boolean(vm_object_elements(vm_object_of(list->priorities))[index]) != 0;
		if (at != 0 && priority != *important)
			return;
		*important = priority;
		values[at] = (struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->values))[index]);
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
			name = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index]);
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
	if (status == 0 && ok)
		status = style_canonical_numbers(&joined, start, style_integer_name(NULL, expansion->name), style_zero_length_name(NULL, expansion->name));
	if (status == 0 && ok) {
		status = vm_string_new_units(realm->heap, joined.data + start, joined.length - start, result);
		if (status == 0)
			*present = 1;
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
 * Finds the last declaration of a shorthand kept whole that sets a property
 * the list does not declare: *present is 1 when one does, and *important
 * its priority.  With result, *present is 1 only when the property's value
 * can be taken out of the shorthand's, and result is that value.
 */
static int
style_whole_part(
	struct vm_realm *realm,
	const struct style_list *list,
	const struct vm_string *name,
	vm_value *result,
	int *present,
	int *important)
{
	const struct vm_string *other;
	const struct vm_string *value;
	struct vm_string *text;
	struct vm_cell *root;
	struct css_whole whole;
	struct wb_units out;
	uint32_t index;
	size_t part;
	int found;
	int status;

	*present = 0;
	*important = 0;
	index = style_whole_find(list, name, vm_object_of(list->names)->length);
	if (index == vm_object_of(list->names)->length) {
		/* Without one, the all shorthand's keyword is the value of each property it sets. */
		for (index = 0; index < vm_object_of(list->names)->length; index++) {
			if (!vm_string_equal_ascii((const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index]), "all") || !style_all_covers(name))
				continue;
			*present = 1;
			*important = vm_to_boolean(vm_object_elements(vm_object_of(list->priorities))[index]);
			if (result != NULL)
				*result = vm_object_elements(vm_object_of(list->values))[index];
		}
		return 0;
	}
	other = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index]);
	*important = vm_to_boolean(vm_object_elements(vm_object_of(list->priorities))[index]);
	if (result == NULL) {
		*present = 1;
		return 0;
	}

	/* The part of its value the property takes: its position, or another longhand. */
	value = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->values))[index]);
	wb_units_init(&out);
	status = css_position_part(other, value, name, &out, &found);
	if (status == 0 && !found) {
		css_whole_init(&whole);
		status = css_whole_split(other, value, 0, &whole, &found);
		part = 0;
		while (found && part < whole.count && !vm_string_equal_ascii(name, whole.names[part]))
			part++;
		found = found && part < whole.count;
		if (status == 0 && found)
			status = wb_units_append(&out, whole.parts[part].data, whole.parts[part].length);
		css_whole_release(&whole);
	}
	if (status == 0 && found) {
		text = vm_string_fixed_units(realm->heap, out.data, out.length);
		if (text == NULL)
			status = ENOMEM;
	}
	wb_units_release(&out);
	if (status != 0 || !found)
		return status;

	/* Succeeded: the value, its numbers as a public view writes them. */
	root = &text->cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	status = style_canonical_factor(realm, name, text, &text);
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;
	*result = vm_value_cell(text);
	*present = 1;
	return 0;
}

/* Writes a shorthand kept whole as its longhands' values make it together, in the order other browsers write them. */
static int
style_canonical_whole(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct css_whole whole;
	struct wb_units text;
	struct vm_string *made;
	struct vm_cell *root;
	int found;
	int valid;
	int status;

	*out = value;
	if (style_whole_of(name) == NULL)
		return 0;
	css_whole_init(&whole);
	wb_units_init(&text);
	status = css_whole_split(name, value, 0, &whole, &found);
	if (status == 0 && found)
		status = css_whole_join(&whole, &text, &found);
	css_whole_release(&whole);
	made = NULL;
	if (status == 0 && found) {
		made = vm_string_fixed_units(realm->heap, text.data, text.length);
		if (made == NULL)
			status = ENOMEM;
	}
	wb_units_release(&text);
	if (status != 0 || made == NULL || vm_string_equal(made, value))
		return status;

	/* Only a value the engine reads takes its place. */
	root = &made->cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	status = style_valid(realm, name, made, 0, &valid);
	vm_heap_remove_root(realm->heap, &root);
	if (status == 0 && valid)
		*out = made;
	return status;
}

/* Tells whether a list-style component is an image value rather than a position or type. */
static int
style_list_style_is_image(
	const uint16_t *units,
	size_t length)
{
	size_t at;

	/* A string is a type, whatever it holds. */
	if (length != 0U && (units[0] == '"' || units[0] == '\''))
		return 0;

	/* Only function-like values other than symbols() are images here. */
	if (length >= 8U && style_units_is(units, 8U, "symbols("))
		return 0;
	for (at = 0; at < length; at++) {
		if (units[at] == '(')
			return 1;
	}
	return 0;
}

/* Reorders a list-style shorthand into canonical position, image, type order. */
static int
style_canonical_list_style(
	struct vm_realm *realm,
	const struct vm_string *name,
	struct vm_string *value,
	struct vm_string **out)
{
	struct wb_units source;
	struct wb_units canonical;
	size_t starts[3];
	size_t ends[3];
	size_t count;
	size_t at;
	size_t len;
	int slot_pos;
	int slot_img;
	int slot_type;
	int none_slots[2];
	int none_count;
	int order[3];
	int first;
	int status;
	uint16_t space;

	*out = value;
	if (!vm_string_equal_ascii(name, "list-style") || style_wide_keyword(value))
		return 0;

	/* Splits the value into top-level whitespace-separated components. */
	wb_units_init(&source);
	wb_units_init(&canonical);
	status = vm_string_append_units(value, &source);
	if (status != 0)
		goto done;
	if (source.length == 0U || style_units_dynamic(source.data, source.length))
		goto done;
	count = style_units_parts(source.data, source.length, 3U, starts, ends, 0);
	if (count < 2U || count > 3U)
		goto done;

	/* Classifies each component into position, image, type, or pending none. */
	slot_pos = -1;
	slot_img = -1;
	slot_type = -1;
	none_count = 0;
	for (at = 0; at < count; at++) {
		len = ends[at] - starts[at];
		if (style_units_wide(source.data + starts[at], len))
			goto done;
		if (style_units_is(source.data + starts[at], len, "inside") ||
		    style_units_is(source.data + starts[at], len, "outside")) {
			if (slot_pos >= 0)
				goto done;
			slot_pos = (int)at;
		} else if (style_units_is(source.data + starts[at], len, "none")) {
			if (none_count >= 2)
				goto done;
			none_slots[none_count] = (int)at;
			none_count++;
		} else if (style_list_style_is_image(source.data + starts[at], len)) {
			if (slot_img >= 0)
				goto done;
			slot_img = (int)at;
		} else {
			if (slot_type >= 0)
				goto done;
			slot_type = (int)at;
		}
	}

	/* Assigns any none tokens to whichever of image and type were not specified. */
	if (none_count == 1) {
		if (slot_img < 0 && slot_type >= 0)
			slot_img = none_slots[0];
		else if (slot_type < 0)
			slot_type = none_slots[0];
		else
			goto done;
	} else if (none_count == 2) {
		if (slot_img >= 0 || slot_type >= 0)
			goto done;
		slot_img = none_slots[0];
		slot_type = none_slots[1];
	}

	/* Serializes the present components in canonical position, image, type order. */
	order[0] = slot_pos;
	order[1] = slot_img;
	order[2] = slot_type;
	first = 1;
	space = ' ';
	for (at = 0; at < 3U && status == 0; at++) {
		if (order[at] < 0)
			continue;
		if (!first)
			status = wb_units_append(&canonical, &space, 1U);
		first = 0;
		if (status == 0)
			status = wb_units_append(&canonical, source.data + starts[order[at]], ends[order[at]] - starts[order[at]]);
	}
	if (status == 0 && canonical.length != 0U) {
		*out = vm_string_fixed_units(realm->heap, canonical.data, canonical.length);
		if (*out == NULL)
			status = ENOMEM;
	}

done:
	wb_units_release(&canonical);
	wb_units_release(&source);
	return status;
}

/* Tells whether a name can be a longhand of a shorthand kept whole whose value can be cut (a false answer of 1 only costs time). */
static int
style_whole_longhand(
	const struct vm_string *name)
{
	return style_name_starts(name, "background-") || style_name_starts(name, "font-") || style_name_starts(name, "line-height") ||
	    style_name_starts(name, "transition-") || style_name_starts(name, "mask-") || style_name_starts(name, "-webkit-mask-") ||
	    style_name_starts(name, "border-image-");
}

/* Tells whether the engine reads a property (each takes initial). */
static int
style_engine_reads(
	struct vm_realm *realm,
	const struct vm_string *name,
	int *known)
{
	struct wb_units text;
	int status;

	wb_units_init(&text);
	status = vm_string_append_units(name, &text);
	if (status == 0)
		status = style_append_ascii(&text, ":initial");
	if (status == 0)
		status = style_valid_text(realm, text.data, text.length, 0, known);
	wb_units_release(&text);
	return status;
}

/*
 * Finds the shorthand kept whole that declares a property last, before a
 * place of the list: its place, or the place given when there is none.
 */
static uint32_t
style_whole_find(
	const struct style_list *list,
	const struct vm_string *name,
	uint32_t before)
{
	const struct vm_string *other;
	uint32_t index;

	for (index = before; index > 0U; index--) {
		other = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index - 1U]);
		if (style_whole_of(other) != NULL && style_whole_covers(other, name))
			return index - 1U;
	}
	return before;
}

/*
 * Puts a longhand's value in the value of the shorthand kept whole at a
 * place of the list.  *merged is 1 when the shorthand's value says it now,
 * and *changed is 0 when it said it before, which leaves the list as it is.
 */
static int
style_whole_merge(
	struct vm_realm *realm,
	struct style_list *list,
	uint32_t index,
	const struct vm_string *name,
	const struct vm_string *value,
	int *merged,
	int *changed)
{
	const struct vm_string *shorthand;
	struct vm_string *made;
	struct vm_cell *root;
	struct css_whole whole;
	struct wb_units text;
	int found;
	int valid;
	int status;

	/* Its value with the longhand's in place (made again only when that is another one). */
	*merged = 0;
	*changed = 0;
	shorthand = vm_string_fix(realm->heap, vm_object_elements(vm_object_of(list->names))[index]);
	if (shorthand == NULL)
		return ENOMEM;
	css_whole_init(&whole);
	wb_units_init(&text);
	status = css_whole_split(shorthand, (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->values))[index]), 0, &whole, &found);
	if (status == 0 && found)
		status = css_whole_set(&whole, name, value, &found, changed);
	*merged = status == 0 && found && !*changed;
	if (status == 0 && found && *changed)
		status = css_whole_join(&whole, &text, &found);
	css_whole_release(&whole);

	/* Leaves a value that says it already, or that cannot. */
	made = NULL;
	if (status == 0 && found && *changed) {
		made = vm_string_fixed_units(realm->heap, text.data, text.length);
		if (made == NULL)
			status = ENOMEM;
	}
	wb_units_release(&text);
	if (status != 0 || made == NULL)
		return status;

	/* Another way of writing the longhand can make the value there already. */
	if (vm_string_equal(made, (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->values))[index]))) {
		*merged = 1;
		*changed = 0;
		return 0;
	}

	/* Kept when the engine reads it. */
	root = &made->cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	status = style_valid(realm, shorthand, made, 0, &valid);
	if (status == 0 && valid) {
		vm_write(realm->heap, vm_object_of(list->values), &vm_object_elements(vm_object_of(list->values))[index], vm_value_cell(made));
		*merged = 1;
	}
	vm_heap_remove_root(realm->heap, &root);
	return status;
}

/* Puts the longhands declared after a shorthand kept whole, with its priority, in its value when it can say them. */
static int
style_whole_gather(
	struct vm_realm *realm,
	struct style_list *list)
{
	const struct vm_string *name;
	const struct vm_string *value;
	uint32_t index;
	uint32_t place;
	int merged;
	int changed;
	int status;

	/* Each declaration after the first, against the shorthands before it. */
	index = 1;
	while (index < vm_object_of(list->names)->length) {
		name = vm_string_fix(realm->heap, vm_object_elements(vm_object_of(list->names))[index]);
		if (name == NULL)
			return ENOMEM;
		place = index;
		if (style_whole_longhand(name))
			place = style_whole_find(list, name, index);
		merged = 0;
		status = 0;
		if (place != index && (vm_to_boolean(vm_object_elements(vm_object_of(list->priorities))[place]) != 0) ==
		    (vm_to_boolean(vm_object_elements(vm_object_of(list->priorities))[index]) != 0)) {
			value = vm_string_fix(realm->heap, vm_object_elements(vm_object_of(list->values))[index]);
			if (value == NULL)
				return ENOMEM;
			status = style_whole_merge(realm, list, place, name, value, &merged, &changed);
		}
		if (status == 0 && merged)
			status = style_list_remove_at(realm, list, index);
		if (status != 0)
			return status;
		if (!merged)
			index++;
	}
	return 0;
}

/* Tells whether a longhand's name (ASCII) is a property or one it sets, or is declared from a place of the list on. */
static int
style_whole_taken(
	const struct style_list *list,
	uint32_t place,
	const struct vm_string *name,
	const char *longhand)
{
	const struct style_whole *whole;
	const struct vm_string *other;
	uint32_t at;
	unsigned in;

	other = name;
	for (at = place; ; at++) {
		if (vm_string_equal_ascii(other, longhand))
			return 1;
		whole = style_whole_of(other);
		for (in = 0; whole != NULL && whole->longhands[in] != NULL; in++) {
			if (strcmp(whole->longhands[in], longhand) == 0)
				return 1;
		}
		if (at >= vm_object_of(list->names)->length)
			return 0;
		other = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[at]);
	}
}

/*
 * Puts the longhands of a shorthand kept whole in its place, but for the
 * ones a property is or sets and the ones declared after it.  *broken is 0
 * when its value is made at run time.  A longhand the engine does not read
 * goes, as nothing is drawn from it.
 */
static int
style_whole_break(
	struct vm_realm *realm,
	struct style_list *list,
	uint32_t index,
	const struct vm_string *name,
	int *broken)
{
	struct css_whole whole;
	struct wb_units both;
	struct vm_string *other;
	struct vm_string *longhand;
	struct vm_string *value;
	struct vm_cell *roots[4];
	const struct wb_units *taken;
	const char *position;
	const char *text;
	unsigned rooted;
	uint32_t place;
	uint32_t at;
	size_t part;
	struct vm_object *names;
	struct vm_object *values;
	struct vm_object *priorities;
	vm_value moved[3];
	int important;
	int found;
	int valid;
	int status;

	/* The values of its longhands, as each reads by itself. */
	*broken = 0;
	other = (struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index]);
	value = (struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->values))[index]);
	important = vm_to_boolean(vm_object_elements(vm_object_of(list->priorities))[index]) != 0;
	roots[0] = &other->cell;
	roots[1] = &value->cell;
	roots[2] = NULL;
	roots[3] = NULL;
	css_whole_init(&whole);
	wb_units_init(&both);
	status = 0;
	for (rooted = 0; rooted < 4U && status == 0; rooted++) {
		status = vm_heap_add_root(realm->heap, &roots[rooted]);
		if (status != 0)
			break;
	}
	if (status == 0)
		status = css_whole_split(other, value, 0, &whole, &found);
	if (status == 0 && found && whole.layers > 1U) {
		css_whole_release(&whole);
		css_whole_init(&whole);
		status = css_whole_split(other, value, 1, &whole, &found);
	}
	if (status != 0 || !found)
		goto cleanup;

	/* The position is one declaration when the property is not a part of it and none is declared after it. */
	status = css_whole_position(&whole, &both, &position);
	if (status == 0)
		status = style_list_remove_at(realm, list, index);
	if (status == 0 && position != NULL && (style_whole_taken(list, index, name, whole.names[1]) ||
	    style_whole_taken(list, index, name, whole.names[2])))
		position = NULL;

	/* Each one in turn, after the ones before it. */
	place = index;
	*broken = 1;
	for (part = 0; part < whole.count && status == 0; part++) {
		text = whole.names[part];
		taken = &whole.parts[part];
		if (position != NULL && part == 1U) {
			text = position;
			taken = &both;
		}
		if ((position != NULL && part == 2U) || style_whole_taken(list, place, name, text))
			continue;
		longhand = vm_atom_from_ascii(realm->heap, text);
		if (longhand == NULL) {
			status = ENOMEM;
			break;
		}
		roots[2] = &longhand->cell;
		value = vm_string_fixed_units(realm->heap, taken->data, taken->length);
		if (value == NULL) {
			status = ENOMEM;
			break;
		}
		roots[3] = &value->cell;
		status = style_valid(realm, longhand, value, 0, &valid);
		if (status != 0 || !valid)
			continue;
		status = style_list_append(realm, list, longhand, value, important);
		if (status != 0)
			break;

		/* From the end to its place. */
		names = vm_object_of(list->names);
		values = vm_object_of(list->values);
		priorities = vm_object_of(list->priorities);
		at = names->length - 1U;
		moved[0] = vm_object_elements(names)[at];
		moved[1] = vm_object_elements(values)[at];
		moved[2] = vm_object_elements(priorities)[at];
		for (; at > place; at--) {
			vm_object_elements(names)[at] = vm_object_elements(names)[at - 1U];
			vm_object_elements(values)[at] = vm_object_elements(values)[at - 1U];
			vm_object_elements(priorities)[at] = vm_object_elements(priorities)[at - 1U];
		}
		vm_object_elements(names)[place] = moved[0];
		vm_object_elements(values)[place] = moved[1];
		vm_object_elements(priorities)[place] = moved[2];
		vm_write_range(realm->heap, names, vm_object_elements(names) + place, names->length - place);
		vm_write_range(realm->heap, values, vm_object_elements(values) + place, values->length - place);
		vm_write_range(realm->heap, priorities, vm_object_elements(priorities) + place, priorities->length - place);
		place++;
	}

cleanup:
	while (rooted != 0U) {
		rooted--;
		vm_heap_remove_root(realm->heap, &roots[rooted]);
	}
	wb_units_release(&both);
	css_whole_release(&whole);
	return status;
}

/*
 * Appends a declaration read from text, in the canonical form a setter
 * gives its value, as its longhands when it is a shorthand that can be
 * split (the name and the value are kept alive by the caller).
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
	vm_value held_value;
	size_t mark;
	unsigned at;
	int ok;
	int status;

	/* The value as a setter keeps it, alive until the list owns it. */
	status = style_canonical_space(realm, name, value, &value);
	if (status != 0)
		return status;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &held_value);
	vm_keep(&held_value, value);
	status = style_canonical_value(realm, name, value, &value);
	vm_keep(&held_value, value);

	/* A shorthand that can be split is its longhands, each with the shorthand's priority. */
	expansion = style_expansion_of(name);
	ok = 0;
	if (status == 0 && expansion != NULL) {
		for (at = 0; at < STYLE_SPLIT_STRINGS; at++)
			split.strings[at] = VM_VALUE_EMPTY;
		vm_pin_local_values(realm->heap, split.strings, STYLE_SPLIT_STRINGS);
		status = style_split_make(realm, expansion, value, &split, &ok);
		for (at = 0; ok && at < expansion->count && status == 0; at++)
			status = style_list_append(realm, list, style_split_name(&split, at), style_split_value(&split, at), important);
	}

	/* Any other property, or a value that stays whole, is one declaration. */
	if (status == 0 && !ok)
		status = style_list_append(realm, list, name, value, important);

	/* The list owns the strings now. */
	vm_pin_leave(realm->heap, mark);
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
	while (index < vm_object_of(list->names)->length) {
		name = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index]);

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
	size_t mark;
	unsigned at;
	uint32_t index;
	int moved;
	int ok;
	int status;

	/* The split's strings are read after calls that may collect. */
	for (at = 0; at < STYLE_SPLIT_STRINGS; at++)
		split.strings[at] = VM_VALUE_EMPTY;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local_values(realm->heap, split.strings, STYLE_SPLIT_STRINGS);

	/* The value's longhands. */
	*changed = 0;
	*whole = 0;
	*place = UINT32_MAX;
	status = style_split_make(realm, expansion, value, &split, &ok);
	if (status != 0)
		goto cleanup;

	/* A value that stays whole replaces what it covers. */
	if (!ok) {
		*whole = 1;
		status = style_remove_covered(realm, list, expansion, 1, 1, changed);
		goto cleanup;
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
		if ((vm_to_boolean(vm_object_elements(vm_object_of(list->priorities))[index]) != 0) == (important != 0) &&
		    vm_string_equal((const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->values))[index]), part))
			continue;
		vm_write(realm->heap, vm_object_of(list->values), &vm_object_elements(vm_object_of(list->values))[index], vm_value_cell(part));
		vm_write(realm->heap, vm_object_of(list->priorities), &vm_object_elements(vm_object_of(list->priorities))[index], vm_value_boolean(important));
		*changed = 1;
		*place = index;
	}

	/* Declarations that went or were appended leave no one place that has changed. */
	if (moved) {
		*changed = 1;
		*place = UINT32_MAX;
	}

cleanup:
	/* The list owns the split's strings now. */
	vm_pin_leave(realm->heap, mark);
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
	int canonical,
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
	size_t value_start;
	unsigned at;
	uint8_t family;
	int priority;
	int complete;
	int omitted;
	int ok;
	int status;

	/* Only a few names are longhands of a shorthand. */
	*grouped = 0;
	name = (const struct vm_string *)vm_value_as_cell(vm_object_elements(vm_object_of(list->names))[index]);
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
		value_start = units->length;
		if (status == 0)
			status = style_expansion_make(realm, expansion, values, units, start, &ok, &omitted);
		if (status == 0 && ok && canonical)
			status = style_canonical_numbers(units, value_start, style_integer_name(NULL, expansion->name), style_zero_length_name(NULL, expansion->name));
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

/* Reads a property name from its UTF-16 units: lower case, but a custom property's as it is. */
static int
style_property_name(
	struct vm_realm *realm,
	struct wb_units *units,
	struct vm_string **name)
{
	size_t index;
	int custom;
	int status;

	/* A custom property's name stays as it is; any other goes to lower case. */
	custom = 0;
	if (units->length >= 2U && units->data[0] == '-' && units->data[1] == '-')
		custom = 1;
	for (index = 0; !custom && index < units->length; index++) {
		if (units->data[index] >= 'A' && units->data[index] <= 'Z')
			units->data[index] = (uint16_t)(units->data[index] + 0x20U);
	}
	status = 0;
	if (!custom)
		status = style_standard_name(units);
	if (status != 0)
		return status;

	/* The name's atom. */
	*name = vm_atom_from_units(realm->heap, units->data, units->length);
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
 * Puts the standard longhand's name, and words, in place of a -webkit- longhand of a mask that takes words of its own
 * (-webkit-mask-composite is mask-composite): an element's declarations keep only the standard ones, as other browsers do.
 * value is NULL where only the name counts, or else a value valid for the name.  Any other name stays as it is.  The
 * caller keeps the new value alive (the name is an atom).
 */
static int
style_mask_standard(
	struct vm_realm *realm,
	struct vm_string **name,
	struct vm_string **value)
{
	const char *standard;
	struct vm_string *atom;
	struct vm_string *made;
	struct wb_units source;
	struct wb_units words;
	int status;

	/* A name of another property stays as it is. */
	standard = css_mask_legacy_standard(*name);
	if (standard == NULL)
		return 0;

	/* The standard name, an atom. */
	atom = vm_atom_from_ascii(realm->heap, standard);
	if (atom == NULL)
		return ENOMEM;
	*name = atom;
	if (value == NULL)
		return 0;

	/* The value in the standard words. */
	wb_units_init(&source);
	wb_units_init(&words);
	status = vm_string_append_units(*value, &source);
	if (status == 0)
		status = css_mask_legacy_words(source.data, source.length, &words);
	made = NULL;
	if (status == 0) {
		made = vm_string_fixed_units(realm->heap, words.data, words.length);
		if (made == NULL)
			status = ENOMEM;
	}
	wb_units_release(&words);
	wb_units_release(&source);
	if (status != 0)
		return status;

	/* Succeeded: the value too is in the standard words. */
	*value = made;
	return 0;
}

/* Maps legacy -webkit-column-break-* shorthands to their standard break-* names and keywords. */
static int
style_webkit_column_break_standard(
	struct vm_realm *realm,
	struct vm_string **name,
	struct vm_string **value,
	int *mapped)
{
	const char *standard;
	const uint16_t *wide;
	const unsigned char *narrow;
	struct vm_string *atom;
	struct vm_string *made;
	uint16_t unit;
	int inside;
	size_t index;
	static const char always_word[] = "always";

	/* Recognizes the three legacy column-break shorthand names. */
	standard = NULL;
	inside = 0;
	if (vm_string_equal_ascii(*name, "-webkit-column-break-before")) {
		standard = "break-before";
	} else if (vm_string_equal_ascii(*name, "-webkit-column-break-after")) {
		standard = "break-after";
	} else if (vm_string_equal_ascii(*name, "-webkit-column-break-inside")) {
		standard = "break-inside";
		inside = 1;
	}
	if (standard == NULL) {
		if (mapped != NULL)
			*mapped = 0;
		return 0;
	}

	/* Replaces the legacy name with the standard break-* atom. */
	atom = vm_atom_from_ascii(realm->heap, standard);
	if (atom == NULL)
		return ENOMEM;
	*name = atom;
	if (mapped != NULL)
		*mapped = 1;
	if (value == NULL || inside || (*value)->length != 6U)
		return 0;

	/* Maps the legacy always keyword to column on break-before and break-after. */
	wide = ((*value)->flags & VM_STRING_WIDE) != 0 ? vm_string_units(*value) : NULL;
	narrow = wide == NULL ? vm_string_latin1(*value) : NULL;
	for (index = 0U; index < 6U; index++) {
		unit = wide != NULL ? wide[index] : narrow[index];
		if ((unit | 0x20U) != (uint16_t)(unsigned char)always_word[index])
			return 0;
	}
	made = vm_atom_from_ascii(realm->heap, "column");
	if (made == NULL)
		return ENOMEM;
	*value = made;

	/* Reports a completed legacy column-break rewrite. */
	return 0;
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

/* Makes the accessor of CSSStyleDeclaration's prototype for a property, under a name. */
static int
style_accessor(
	struct vm_realm *realm,
	const char *name,
	struct vm_string *property,
	vm_value *value)
{
	vm_value getter;
	struct vm_function *setter;
	struct vm_accessor *accessor;
	struct vm_cell *roots[3];
	char function_name[STYLE_NAME_MAX + 4U];
	unsigned registered;
	struct vm_function *made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &getter);

	/* The getter and the setter, which keep the property's name. */
	roots[0] = &property->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	while (registered < 3U) {
		status = vm_heap_add_root(realm->heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* Both functions retain the same property name for later callbacks. */
	(void)snprintf(function_name, sizeof(function_name), "get %s", name);
	status = js_builtin_function(realm, function_name, 0, style_member_get, NULL, &made);
	if (status != 0)
		goto cleanup;
	getter = vm_value_cell(made);
	roots[1] = vm_value_as_cell(getter);
	vm_function_of(getter)->data = vm_value_cell(property);
	vm_heap_barrier(realm->heap, vm_value_as_cell(getter), property);
	(void)snprintf(function_name, sizeof(function_name), "set %s", name);
	status = js_builtin_function(realm, function_name, 1, style_member_set, NULL, &setter);
	if (status != 0)
		goto cleanup;
	roots[2] = &setter->object.cell;
	setter->data = vm_value_cell(property);
	vm_heap_barrier(realm->heap, &setter->object.cell, property);

	/* The accessor, which takes the two functions before anything else is allocated. */
	accessor = vm_accessor_create(realm->heap, getter, vm_value_cell(setter));
	if (accessor == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	*value = vm_value_cell(accessor);

cleanup:
	/* The roots are let go once the accessor holds the functions. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Reports a failed function or accessor. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the accessor is made. */
	return vm_pin_return(realm->heap, mark, 0);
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

/*
 * Reports the rule an element's or a computed declaration is of: none.  (A rule's declarations answer with their rule
 * themselves.)
 */
static int
style_parent_rule(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int computed;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a declaration has a parent rule. */
	computed = bind_computed_element(this_value, &element);
	if (!computed) {
		status = style_element(realm, this_value, &element);
		if (status != 0)
			return status;
	}
	*result = VM_VALUE_NULL;

	/* Succeeded: no rule. */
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

	/* They are read after calls that may collect. */
	vm_pin_local(realm->heap, &list.names);
	vm_pin_local(realm->heap, &list.values);
	vm_pin_local(realm->heap, &list.priorities);
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0)
		return status;

	/* Their text. */
	wb_units_init(&units);
	status = style_serialize(realm, &list, 1, &units, NULL, NULL, NULL);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* As a string. */
	status = vm_string_new_units(realm->heap, units.data, units.length, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the text. */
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
	struct vm_string *written;
	struct vm_string *name;
	struct vm_string *value;
	struct wb_units units;
	uint32_t index;
	int clean;
	int important;
	int valid;
	int readback;
	int status;

	/* The element. */
	*result = VM_VALUE_UNDEFINED;
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The text's characters. */
	wb_units_init(&units);
	status = bind_value_to_units(realm, js_argument(args, count, 0), &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* The text's declarations, into a list of their own. */
	vm_pin_local(realm->heap, &given.names);
	vm_pin_local(realm->heap, &given.values);
	vm_pin_local(realm->heap, &given.priorities);
	status = style_list_create(realm, &given);
	if (status == 0)
		status = style_parse(realm, units.data, units.length, style_element_quirks(element), &given, &clean);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* The ones the engine reads (the text's declarations have each property once). */
	vm_pin_local(realm->heap, &kept.names);
	vm_pin_local(realm->heap, &kept.values);
	vm_pin_local(realm->heap, &kept.priorities);
	status = style_list_create(realm, &kept);
	if (status != 0)
		return status;
	for (index = 0; index < vm_object_of(given.names)->length; index++) {
		name = vm_string_fix(realm->heap, vm_object_elements(vm_object_of(given.names))[index]);
		if (name == NULL)
			return ENOMEM;
		value = vm_string_fix(realm->heap, vm_object_elements(vm_object_of(given.values))[index]);
		if (value == NULL)
			return ENOMEM;
		important = vm_to_boolean(vm_object_elements(vm_object_of(given.priorities))[index]);
		status = style_valid(realm, name, value, style_element_quirks(element), &valid);
		if (status != 0)
			return status;
		if (!valid)
			continue;
		status = style_list_append(realm, &kept, name, value, important);
		if (status != 0)
			return status;
	}

	/* Succeeded: the attribute holds them. */
	status = style_write(realm, element, &kept, NULL, &starts, &written, &readback);
	if (status == 0 && clean && readback && element->inline_style_source == written)
		(void)style_cache_store(realm, element, &kept, vm_value_cell(written), 1, &starts);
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

	/* A computed declaration lists the properties it reports, none for an element outside a shown document. */
	computed = bind_computed_element(this_value, &element);
	if (computed) {
		*result = vm_value_int32((int32_t)bind_computed_length(element));
		return 0;
	}

	/* The element's declarations. */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;

	/* They are read after calls that may collect. */
	vm_pin_local(realm->heap, &list.names);
	vm_pin_local(realm->heap, &list.values);
	vm_pin_local(realm->heap, &list.priorities);
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0)
		return status;

	/* Succeeded: how many. */
	*result = vm_value_int32((int32_t)vm_object_of(list.names)->length);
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
	struct vm_string *name;
	uint32_t index;
	int computed;
	int status;

	/* A computed declaration names its properties in its order. */
	computed = bind_computed_element(this_value, &element);
	if (computed) {
		status = vm_to_uint32(realm, js_argument(args, count, 0), &index);
		if (status != 0)
			return status;
		status = bind_computed_name(element, index, &name);
		if (status != 0)
			return status;
		if (name == NULL)
			return bind_string(realm, "", result);
		*result = vm_value_cell(name);
		return 0;
	}

	/* The element's declarations and the place. */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, js_argument(args, count, 0), &index);
	if (status != 0)
		return status;

	/* They are read after calls that may collect. */
	vm_pin_local(realm->heap, &list.names);
	vm_pin_local(realm->heap, &list.values);
	vm_pin_local(realm->heap, &list.priorities);
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0)
		return status;

	/* A place past the end has no name. */
	if (index >= vm_object_of(list.names)->length) {
		status = bind_string(realm, "", result);
		return status;
	}

	/* Succeeded: the name. */
	*result = vm_object_elements(vm_object_of(list.names))[index];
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
	struct vm_string *name;
	struct wb_units units;
	vm_value held_name;
	int computed;
	int status;

	/* A computed declaration's value is the element's resolved one. */
	computed = bind_computed_element(this_value, &element);
	if (computed) {
		wb_units_init(&units);
		status = bind_value_to_units(realm, js_argument(args, count, 0), &units);
		if (status == 0)
			status = style_property_name(realm, &units, &name);
		wb_units_release(&units);
		if (status != 0)
			return status;
		vm_pin_local(realm->heap, &held_name);
		vm_keep(&held_name, name);
		status = bind_computed_value(realm, element, name, result);
		if (status != 0)
			return status;

		/* Succeeded: the requested declaration view is available. */
		return 0;
	}

	/* The element and the name. */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	wb_units_init(&units);
	status = bind_value_to_units(realm, js_argument(args, count, 0), &units);
	if (status == 0)
		status = style_property_name(realm, &units, &name);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* What the declarations give it. */
	status = style_declared(realm, element, name, result);
	if (status != 0)
		return status;

	/* An absent declaration yields the ordinary empty string. */
	if (*result == VM_VALUE_UNDEFINED) {
		status = bind_string(realm, "", result);
		if (status != 0)
			return status;
	}

	/* Succeeded: the requested declaration view is available. */
	return 0;
}

/*
 * Reports a property's value as an element's declarations give it (a
 * shorthand's from its longhands), or undefined when they do not declare it.
 */
static int
style_declared(
	struct vm_realm *realm,
	struct dom_element *element,
	struct vm_string *name,
	vm_value *result)
{
	struct style_list list;
	struct vm_string *value;
	vm_value held_name;
	size_t mark;
	uint32_t index;
	int present;
	int important;
	int status;

	/* A -webkit- mask longhand's declarations are under the standard name. */
	*result = VM_VALUE_UNDEFINED;
	status = style_mask_standard(realm, &name, NULL);
	if (status != 0)
		return status;

	/* The name and the declarations are read after calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &held_name);
	vm_keep(&held_name, name);
	vm_pin_local(realm->heap, &list.names);
	vm_pin_local(realm->heap, &list.values);
	vm_pin_local(realm->heap, &list.priorities);
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A property not declared itself may be a shorthand, or a part of one kept whole. */
	present = style_find(&list, name, &index);
	if (!present) {
		status = style_expansion_get(realm, &list, name, result, &present);
		if (status == 0 && !present)
			status = style_whole_part(realm, &list, name, result, &present, &important);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (!present)
			*result = VM_VALUE_UNDEFINED;

		/* Succeeded: a synthesized shorthand supplied the value, or the property is absent. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* An animation shorthand the declarations no longer say as a whole is empty. */
	if (style_animation_unwritable(&list, name)) {
		status = bind_string(realm, "", result);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A canonical number view does not round the declaration used by later layout or CSSOM writes. */
	value = vm_string_fix(realm->heap, vm_object_elements(vm_object_of(list.values))[index]);
	if (value == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = style_canonical_factor(realm, name, value, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the declaration's public value. */
	*result = vm_value_cell(value);
	return vm_pin_return(realm->heap, mark, 0);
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
	struct wb_units units;
	vm_value held_name;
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
	wb_units_init(&units);
	status = bind_value_to_units(realm, js_argument(args, count, 0), &units);
	if (status == 0)
		status = style_property_name(realm, &units, &name);
	wb_units_release(&units);
	if (status != 0)
		return status;
	status = style_mask_standard(realm, &name, NULL);
	if (status != 0)
		return status;
	status = style_webkit_column_break_standard(realm, &name, NULL, NULL);
	if (status != 0)
		return status;

	/* The name and the declarations are read after calls that may collect. */
	vm_pin_local(realm->heap, &held_name);
	vm_keep(&held_name, name);
	vm_pin_local(realm->heap, &list.names);
	vm_pin_local(realm->heap, &list.values);
	vm_pin_local(realm->heap, &list.priorities);
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0)
		return status;

	/* Whether the property is there and important. */
	important = 0;
	present = style_find(&list, name, &index);
	if (present)
		important = vm_to_boolean(vm_object_elements(vm_object_of(list.priorities))[index]);
	else
		important = style_expansion_important(&list, name);
	if (!present && !important)
		(void)style_whole_part(realm, &list, name, NULL, &present, &important);

	/* The priority's word. */
	if (important) {
		status = bind_string(realm, "important", result);
	} else {
		status = bind_string(realm, "", result);
	}

	/* A string that could not be made. */
	if (status != 0)
		return status;

	/* Succeeded: the word. */
	return 0;
}

/* Tells whether a priority is the word important, ASCII letters in any case. */
static int
style_word_important(
	const struct vm_string *priority)
{
	static const char word[] = "important";
	uint32_t index;

	/* The word's letters and no more. */
	if (priority->length != sizeof(word) - 1U)
		return 0;
	for (index = 0; index < priority->length; index++) {
		if ((vm_string_at(priority, index) | 0x20U) != (uint16_t)word[index])
			return 0;
	}

	/* Succeeded: it is the word. */
	return 1;
}

/*
 * Sets a property to a value with an optional "important" priority; an
 * empty value, or null, removes it (setProperty).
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
	struct wb_units units;
	vm_value old_value;
	unsigned registered;
	char message[128];
	int important;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &old_value);

	/* The element, the name, the value and the priority. */
	*result = VM_VALUE_UNDEFINED;
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	if (count < 2U) {
		snprintf(message, sizeof(message), "Failed to execute 'setProperty' on 'CSSStyleDeclaration': 2 arguments required, but only %u present.", count);
		return vm_throw_type_error(realm, message);
	}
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
	wb_units_init(&units);
	status = bind_value_to_units(realm, js_argument(args, count, 0), &units);
	if (status == 0)
		status = style_property_name(realm, &units, &name);
	wb_units_release(&units);
	if (status != 0)
		goto cleanup;
	roots[0] = &name->cell;
	value = NULL;
	if (js_argument(args, count, 1) != VM_VALUE_NULL) {
		status = bind_to_string(realm, js_argument(args, count, 1), &value);
		if (status != 0)
			goto cleanup;
		roots[1] = &value->cell;
	}
	priority = NULL;
	if (count > 2U && args[2] != VM_VALUE_UNDEFINED && args[2] != VM_VALUE_NULL) {
		status = bind_to_string(realm, args[2], &priority);
		if (status != 0)
			goto cleanup;
		roots[2] = &priority->cell;
	}

	/* An empty value, or null, removes the property. */
	if (value == NULL || value->length == 0) {
		status = style_remove(realm, element, name, &old_value);
		goto cleanup;
	}

	/* The name must be a property's as it is, or a custom property's of name characters. */
	if (!style_name_settable(name))
		goto cleanup;

	/* The priority must be "important", in any case, or nothing. */
	important = 0;
	if (priority != NULL && priority->length != 0) {
		important = style_word_important(priority);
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
	struct wb_units units;
	int status;

	/* The element and the name. */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	wb_units_init(&units);
	status = bind_value_to_units(realm, js_argument(args, count, 0), &units);
	if (status == 0)
		status = style_property_name(realm, &units, &name);
	wb_units_release(&units);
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
	size_t mark;
	int status;

	/* The object in use: the caller may have one that was replaced. */
	declaration = vm_const_object_now(declaration);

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

	/* The declarations item reads. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &list.names);
	vm_pin_local(realm->heap, &list.values);
	vm_pin_local(realm->heap, &list.priorities);
	status = style_read(realm, (struct dom_element *)node, &list, 0, NULL, NULL);
	if (status != 0)
		goto cleanup;

	/* Succeeded: how many there are, and the name at the index. */
	*length = vm_object_of(list.names)->length;
	if (index < *length)
		*name = vm_object_elements(vm_object_of(list.names))[index];

cleanup:
	/* The list is let go once its name is the caller's. */
	vm_pin_leave(realm->heap, mark);
	return status;
}

/* Supplies the read-only entry of an index that has a declaration, and leaves every other key to ordinary storage. */
static int
style_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct dom_node *node;
	struct vm_heap *heap;
	uint32_t length;
	uint32_t index;
	vm_value object_value;
	vm_value name;
	size_t mark;
	int is_index;
	int status;

	/* Only an index of a declaration is the declaration's. */
	is_index = bind_legacy_index_key(key, &index);
	if (!is_index)
		return 0;

	/* Resolves the element's heap before pinning the object and name across style_native_name. */
	node = bind_node_of(vm_object_now(object)->internal);
	if (node == NULL || node->type != DOM_ELEMENT || node->document == NULL || node->document->heap == NULL)
		return 0;
	heap = node->document->heap;

	/* Keeps the declaration object and returned name pinned while reading declarations. */
	mark = vm_pin_enter(heap);
	object_value = vm_value_cell(object);
	vm_pin_argument(heap, &object_value);
	vm_pin_local(heap, &name);

	/* Looks up the declared property name at the index. */
	status = style_native_name(vm_object_of(object_value), index, &name, &length);
	if (status != 0)
		return vm_pin_return(heap, mark, -status);
	if (name == VM_VALUE_EMPTY)
		return vm_pin_return(heap, mark, 0);

	/* Succeeded: the name, as an entry that is not writable. */
	property->temporary = name;
	property->holder = vm_object_of(object_value);
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE;
	return vm_pin_return(heap, mark, 1);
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
	size_t mark;
	int status;

	UNUSED_PARAMETER(heap);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &key);

	/* How many declarations there are. */
	status = style_native_name(object, UINT32_MAX, &key, &length);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	if (length > (uint32_t)INT32_MAX)
		length = (uint32_t)INT32_MAX;

	/* Each index as the key a script's access gives it. */
	for (index = 0; index < length; index++) {
		key = vm_value_int32((int32_t)index);
		status = wb_vector_push(keys, &key);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* Succeeded: the keys. */
	return vm_pin_return(heap, mark, 0);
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
	size_t mark;
	int status;

	UNUSED_PARAMETER(heap);

	/* Every other key is deleted as an ordinary property. */
	*handled = 0;
	*deleted = 1;
	is_index = bind_legacy_index_key(key, &index);
	if (!is_index)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &name);

	/* An index with a declaration stays; one without succeeds. */
	*handled = 1;
	status = style_native_name(object, index, &name, &length);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	if (name != VM_VALUE_EMPTY)
		*deleted = 0;
	return vm_pin_return(heap, mark, 0);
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
	int important;
	int computed;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The property; a computed declaration's value is the element's resolved one. */
	callee = js_builtin_callee(realm);
	name = vm_string_fix(realm->heap, callee->data);
	if (name == NULL)
		return ENOMEM;
	computed = bind_computed_element(this_value, &element);
	if (computed) {
		status = bind_computed_value(realm, element, name, result);
		if (status != 0)
			return status;

		/* Succeeded: the requested declaration view is available. */
		return 0;
	}

	/* The element and the declarations (an atom name needs no root). */
	status = style_element(realm, this_value, &element);
	if (status != 0)
		return status;
	status = style_mask_standard(realm, &name, NULL);
	if (status != 0)
		return status;

	/* They are read after calls that may collect. */
	vm_pin_local(realm->heap, &list.names);
	vm_pin_local(realm->heap, &list.values);
	vm_pin_local(realm->heap, &list.priorities);
	status = style_read(realm, element, &list, 0, NULL, NULL);
	if (status != 0)
		return status;

	/* A property not there is the empty string. */
	present = style_find(&list, name, &index);
	if (!present) {
		status = style_expansion_get(realm, &list, name, result, &present);
		if (status == 0 && !present)
			status = style_whole_part(realm, &list, name, result, &present, &important);
		if (status != 0)
			return status;

		/* A synthesized shorthand already supplied the public value. */
		if (present)
			return 0;
	}

	/* An animation shorthand the declarations no longer say as a whole is empty, as an absent one is. */
	if (present && style_animation_unwritable(&list, name))
		present = 0;

	/* An absent declaration yields the ordinary empty string. */
	if (!present) {
		status = bind_string(realm, "", result);
		if (status != 0)
			return status;

		/* Succeeded: the requested declaration view is available. */
		return 0;
	}

	/* A canonical number view does not round the declaration used by later layout or CSSOM writes. */
	value = vm_string_fix(realm->heap, vm_object_elements(vm_object_of(list.values))[index]);
	if (value == NULL)
		return ENOMEM;
	status = style_canonical_factor(realm, name, value, &value);
	if (status != 0)
		return status;

	/* Succeeded: the native declaration's public value is available. */
	*result = vm_value_cell(value);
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
	name = vm_string_fix(realm->heap, callee->data);
	if (name == NULL)
		return ENOMEM;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &old_value);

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
