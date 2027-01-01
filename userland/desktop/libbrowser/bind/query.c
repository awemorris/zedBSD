/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Selectors API, classList and dataset (ws074-p031).
 *
 * querySelector and querySelectorAll (of documents, fragments and
 * elements), matches and closest parse the script's selector list with
 * the style engine's parser and match it with the cascade's matching, in
 * a style engine the host keeps for scripts.  querySelectorAll's list is a
 * static NodeList of the matches found when it is asked for; a member gets
 * its object when it is read.
 *
 * classList is a DOMTokenList over the element's class attribute (and the
 * sandbox, relList and htmlFor lists are the same over their own attributes,
 * with the tokens supports() knows): each change reads the attribute's
 * words, changes the set and writes it back.  A list answers an index with
 * the word at that place (each word once, in order) as a read-only entry.
 * dataset is a DOMStringMap that follows the element's data-* attributes: a
 * name reads the attribute, setting a name writes the attribute (a new one
 * if the element had none) and deleting a name removes it.  A new list and
 * a new map are made each time they are asked for.
 */

#include "bind/internal.h"
#include "css/css.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The prefix of the attributes dataset reflects. */
#define QUERY_DATA_PREFIX	"data-"

/* The length of that prefix. */
#define QUERY_DATA_PREFIX_LENGTH	5U

/* Selectors longer than this many UTF-16 code units bypass the 64-entry parse cache. */
#define QUERY_CACHE_MAX_LENGTH		1024U

/*
 * The kinds of DOMTokenList: the attribute a list reflects and the tokens
 * supports() knows (a table ending in NULL, or NULL for a list with none).
 * A list keeps the number of its kind in its object's reserved field.
 */
struct token_list_kind {
	const char *attribute;
	const char *const *supported;
};

/* The kinds, in the order the numbers below give. */
#define TOKEN_LIST_CLASS	0U
#define TOKEN_LIST_SANDBOX	1U
#define TOKEN_LIST_REL_LINK	2U
#define TOKEN_LIST_REL_ANCHOR	3U
#define TOKEN_LIST_HTML_FOR	4U
#define TOKEN_LIST_BLOCKING	5U
#define TOKEN_LIST_PART		6U
#define TOKEN_LIST_KINDS	7U

/* The sandboxing tokens an iframe's sandbox list supports. */
static const char *const token_list_sandbox_tokens[] = {
	"allow-downloads", "allow-forms", "allow-modals", "allow-orientation-lock", "allow-pointer-lock",
	"allow-popups", "allow-popups-to-escape-sandbox", "allow-presentation", "allow-same-origin",
	"allow-scripts", "allow-storage-access-by-user-activation", "allow-top-navigation",
	"allow-top-navigation-by-user-activation", NULL
};

/* The link types a link element's relList supports. */
static const char *const token_list_link_tokens[] = {
	"alternate", "canonical", "compression-dictionary", "dns-prefetch", "icon", "manifest", "modulepreload",
	"next", "preconnect", "prefetch", "preload", "prerender", "stylesheet", "apple-touch-icon", NULL
};

/* The link types an a or area element's relList supports. */
static const char *const token_list_anchor_tokens[] = {
	"noopener", "noreferrer", "opener", NULL
};

/* The blocking tokens a script element's blocking list supports. */
static const char *const token_list_blocking_tokens[] = {
	"render", NULL
};

/* The table of the kinds, indexed by their numbers. */
static const struct token_list_kind token_list_kinds[TOKEN_LIST_KINDS] = {
	{ "class", NULL },
	{ "sandbox", token_list_sandbox_tokens },
	{ "rel", token_list_link_tokens },
	{ "rel", token_list_anchor_tokens },
	{ "for", NULL },
	{ "blocking", token_list_blocking_tokens },
	{ "part", NULL }
};

static int token_list_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int token_list_value_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int token_list_value_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int token_list_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int token_list_contains(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int token_list_add(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int token_list_remove(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int token_list_toggle(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int token_list_replace(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int token_list_supports(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * The attributes of DOMTokenList.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute token_list_attributes[] = {
	{ "length", token_list_length, NULL },
	{ "value", token_list_value_get, token_list_value_set },
	{ NULL, NULL, NULL }
};

/*
 * The operations of DOMTokenList.  The table is constant for the life of
 * the program.
 */
static const struct bind_operation token_list_operations[] = {
	{ "item", 1, token_list_item },
	{ "contains", 1, token_list_contains },
	{ "add", 0, token_list_add },
	{ "remove", 0, token_list_remove },
	{ "toggle", 1, token_list_toggle },
	{ "replace", 2, token_list_replace },
	{ "supports", 1, token_list_supports },
	{ "toString", 0, token_list_value_get },
	{ NULL, 0, NULL }
};

/*
 * The DOMTokenList interface (classList).
 */
const struct bind_interface bind_dom_token_list_interface = {
	"DOMTokenList", BIND_NO_PARENT, 0, NULL, token_list_attributes, token_list_operations, NULL
};

/*
 * The DOMStringMap interface (dataset), whose members are the accessors
 * each map is made with.
 */
const struct bind_interface bind_dom_string_map_interface = {
	"DOMStringMap", BIND_NO_PARENT, 0, NULL, NULL, NULL, NULL
};

static uint32_t query_context_flags(const struct dom_node *root);
static int query_prepare(struct vm_realm *realm, struct bind_window *window, const struct dom_node *root, const vm_value *args, unsigned count, const char *method, struct css_engine **engine, const struct css_query **query, int *owned);
static int query_root(struct vm_realm *realm, vm_value this_value, struct dom_node **root);
static int query_element_this(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int query_matches(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, const char *method, vm_value *result);
static int query_find(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, int all, vm_value *result);
static int token_list_element(struct vm_realm *realm, vm_value this_value, struct dom_element **element, const struct token_list_kind **kind);
static int token_list_read(struct vm_realm *realm, struct dom_element *element, const struct token_list_kind *kind, struct vm_object **tokens);
static int token_list_write(struct vm_realm *realm, struct dom_element *element, const struct token_list_kind *kind, struct vm_object *tokens);
static int token_list_make(struct vm_realm *realm, vm_value this_value, unsigned kind, vm_value *result);
static int token_list_element_this(struct vm_realm *realm, vm_value this_value, unsigned kind, struct dom_element **element);
static unsigned token_list_slot(unsigned kind);
static int token_list_assign(struct vm_realm *realm, struct dom_element *element, const struct token_list_kind *kind, const vm_value *args, unsigned count);
static int token_list_supported(const struct vm_string *token, const char *name);
static int token_list_index(const struct vm_object *tokens, const struct vm_text *token, uint32_t *index);
static int token_list_append(struct vm_realm *realm, struct vm_object *tokens, vm_value token);
static int token_list_remove_at(struct vm_realm *realm, struct vm_object *tokens, uint32_t index);
static int token_list_word(const struct vm_object *list, uint32_t index, struct vm_string **word, uint32_t *count);
static int token_list_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int token_list_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int token_list_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int token_list_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int token_list_prevent_extensions(struct vm_object *object, int *allowed);

/* The policy of a list's indexed words: read-only entries for the indices, ordinary properties for every other key. */
static const struct vm_native_operations token_list_native = {
	token_list_get_own,
	token_list_own_keys,
	token_list_define,
	token_list_delete,
	token_list_prevent_extensions, NULL, NULL
};
static int token_list_token(struct vm_realm *realm, vm_value value, vm_value *token);
static int string_map_name(struct vm_heap *heap, const struct vm_string *attribute, struct vm_string **name);
static struct dom_element *string_map_owner(const struct vm_object *map);
static int string_map_units(vm_value key, struct wb_units *units, int *named, int *hyphen);
static struct dom_attribute *string_map_find(const struct dom_element *element, const struct wb_units *units);
static int string_map_lookup(struct vm_object *object, vm_value key, struct dom_element **element, struct dom_attribute **attribute);
static int string_map_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int string_map_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int string_map_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int string_map_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int string_map_prevent_extensions(struct vm_object *object, int *allowed);

/* The policy of a map's names: each data-* attribute is an entry, set and deleted through the attribute. */
static const struct vm_native_operations string_map_native = {
	string_map_get_own,
	string_map_own_keys,
	string_map_define,
	string_map_delete,
	string_map_prevent_extensions, NULL, NULL
};
static int query_is_space(uint16_t unit);
static int query_has_prefix(const struct vm_string *string, const char *ascii);

/*
 * Finds the first element a selector list matches among the descendants
 * of a document, fragment or element (querySelector), or null.
 */
int
bind_query_selector(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The first match. */
	status = query_find(realm, this_value, args, count, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the element or null. */
	return 0;
}

/*
 * Lists every element a selector list matches among the descendants of a
 * document, fragment or element, in tree order (querySelectorAll).
 */
int
bind_query_selector_all(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Every match. */
	status = query_find(realm, this_value, args, count, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: the list. */
	return 0;
}

/* Tells whether an element matches a selector list. */
int
bind_matches(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* Its errors name matches(). */
	status = query_matches(realm, this_value, args, count, "matches", result);
	return status;
}

/* matches() by its older name, which its errors give. */
int
bind_webkit_matches_selector(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The same test. */
	status = query_matches(realm, this_value, args, count, "webkitMatchesSelector", result);
	return status;
}

/* Tells whether an element matches a selector list, for the method its errors name. */
static int
query_matches(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	const char *method,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct css_engine *engine;
	const struct css_query *query;
	int owned;
	int matches;
	int status;

	/* The element. */
	window = bind_window_of(realm);
	status = query_element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Selects the receiver's owner rather than the borrowed method's realm (a template's contents, that of the document they are for). */
	if (bind_document_window(element->node.document) != NULL)
		window = bind_document_window(element->node.document);

	/* Parses or looks up the selector list and readies the engine. */
	status = query_prepare(realm, window, &element->node, args, count, method, &engine, &query, &owned);
	if (status != 0)
		return status;

	/* The element itself (and :scope); without an engine nothing matches. */
	matches = 0;
	if (engine != NULL) {
		css_engine_query_scope(engine, element);
		matches = css_engine_query_matches(engine, element, query);
		css_engine_query_scope(engine, NULL);
	}
	if (owned)
		css_query_destroy((struct css_query *)query);

	/* Succeeded: whether it matches. */
	*result = vm_value_boolean(matches);
	return 0;
}

/*
 * Finds the nearest inclusive ancestor of an element that matches a
 * selector list (closest), or null.
 */
int
bind_closest(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct css_engine *engine;
	const struct css_query *query;
	struct dom_node *walk;
	int owned;
	int matches;
	int status;

	/* The element. */
	window = bind_window_of(realm);
	status = query_element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* Selects the receiver's owner rather than the borrowed method's realm (a template's contents, that of the document they are for). */
	if (bind_document_window(element->node.document) != NULL)
		window = bind_document_window(element->node.document);

	/* Parses or looks up the selector list and readies the engine. */
	status = query_prepare(realm, window, &element->node, args, count, "closest", &engine, &query, &owned);
	if (status != 0)
		return status;

	/* The element, then each ancestor element, until one matches (:scope is the element). */
	matches = 0;
	walk = &element->node;
	if (engine != NULL)
		css_engine_query_scope(engine, element);
	while (engine != NULL && walk != NULL) {
		if (walk->type == DOM_ELEMENT) {
			matches = css_engine_query_matches(engine, (struct dom_element *)walk, query);
			if (matches)
				break;
		}

		/* The parent. */
		walk = walk->parent;
	}

	/* The list is done with. */
	if (owned)
		css_query_destroy((struct css_query *)query);
	if (engine != NULL)
		css_engine_query_scope(engine, NULL);

	/* None matches. */
	if (!matches) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: the nearest one that matches. */
	status = bind_wrap(window, walk, result);
	if (status != 0)
		return status;
	return 0;
}

/* Checks that the receiver is an element implementing the interface of the requested DOMTokenList kind. */
static int
token_list_element_this(
	struct vm_realm *realm,
	vm_value this_value,
	unsigned kind,
	struct dom_element **element)
{
	struct dom_element *candidate;
	int status;
	int allowed;

	/* Must first be a DOM element. */
	status = query_element_this(realm, this_value, &candidate);
	if (status != 0)
		return status;

	/* Checks the element interface for kinds narrower than Element.classList. */
	allowed = 0;
	switch (kind) {
	case TOKEN_LIST_CLASS:
	case TOKEN_LIST_PART:
		allowed = 1;
		break;
	case TOKEN_LIST_SANDBOX:
		if (candidate->ns == DOM_NS_HTML && candidate->tag == DOM_TAG_IFRAME)
			allowed = 1;
		break;
	case TOKEN_LIST_REL_LINK:
		if (candidate->ns == DOM_NS_HTML && candidate->tag == DOM_TAG_LINK)
			allowed = 1;
		break;
	case TOKEN_LIST_REL_ANCHOR:
		if (candidate->ns == DOM_NS_HTML &&
		    (candidate->tag == DOM_TAG_A || candidate->tag == DOM_TAG_AREA || candidate->tag == DOM_TAG_FORM)) {
			allowed = 1;
		} else if (candidate->ns == DOM_NS_SVG && candidate->tag == DOM_TAG_A) {
			allowed = 1;
		}
		break;
	case TOKEN_LIST_HTML_FOR:
		if (candidate->ns == DOM_NS_HTML && candidate->tag == DOM_TAG_OUTPUT)
			allowed = 1;
		break;
	case TOKEN_LIST_BLOCKING:
		if (candidate->ns == DOM_NS_HTML &&
		    (candidate->tag == DOM_TAG_SCRIPT || candidate->tag == DOM_TAG_LINK || candidate->tag == DOM_TAG_STYLE))
			allowed = 1;
		break;
	default:
		break;
	}

	/* Rejects elements that do not implement the property's interface. */
	if (!allowed) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the element implements the interface for this token list kind. */
	*element = candidate;
	return 0;
}

/* Names the element's place that keeps the list of a kind: rel, sandbox and for share one, which no element has two of. */
static unsigned
token_list_slot(
	unsigned kind)
{
	if (kind == TOKEN_LIST_CLASS)
		return 0U;
	if (kind == TOKEN_LIST_PART)
		return 1U;
	if (kind == TOKEN_LIST_BLOCKING)
		return 3U;

	/* Succeeded: one of rel, sandbox and for. */
	return 2U;
}

/*
 * Gives the DOMTokenList of a kind over an element, the same object each time:
 * the element keeps it once made, and it keeps the element's object and the
 * number of the kind.
 */
static int
token_list_make(
	struct vm_realm *realm,
	vm_value this_value,
	unsigned kind,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct vm_object *list;
	unsigned slot;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);

	/* The element implementing the property's interface. */
	window = bind_window_of(realm);
	status = token_list_element_this(realm, this_value, kind, &element);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The element gives the same list every time. */
	slot = token_list_slot(kind);
	if (element->token_lists[slot] != NULL) {
		*result = vm_value_cell(element->token_lists[slot]);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The list, which keeps the element's object. */
	list = vm_object_create(realm->heap, window->prototypes[BIND_DOM_TOKEN_LIST]);
	if (list == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	list->kind = VM_KIND_PLATFORM;
	list->reserved = kind;
	list->internal = this_value;
	list->native_operations = &token_list_native;

	/* The element keeps it. */
	element->token_lists[slot] = list;
	dom_node_barrier(&element->node, list);

	/* Succeeded: the list. */
	*result = vm_value_cell(list);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes the DOMTokenList of an element's class attribute (classList).
 */
int
bind_class_list(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The list of the class attribute. */
	return token_list_make(realm, this_value, TOKEN_LIST_CLASS, result);
}

/*
 * Sets an element's class attribute to a value's string (classList is
 * PutForwards=value, so assigning to it does not throw in strict code).
 */
int
bind_class_list_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	/* Nothing is returned. */
	*result = VM_VALUE_UNDEFINED;

	/* The element. */
	status = query_element_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The class attribute takes the string as it is. */
	return token_list_assign(realm, element, &token_list_kinds[TOKEN_LIST_CLASS], args, count);
}

/*
 * Reports the DOMTokenList of an element's part attribute (part), the same
 * object each time.
 */
int
bind_part_list_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The list of the part attribute. */
	return token_list_make(realm, this_value, TOKEN_LIST_PART, result);
}

/* Sets an element's part attribute to a value's string (part is PutForwards=value). */
int
bind_part_list_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	int status;

	*result = VM_VALUE_UNDEFINED;
	status = token_list_element_this(realm, this_value, TOKEN_LIST_PART, &element);
	if (status != 0)
		return status;
	return token_list_assign(realm, element, &token_list_kinds[TOKEN_LIST_PART], args, count);
}

/*
 * The getter and setter of a member that is a DOMTokenList over an attribute: the getter makes the list, and the
 * setter forwards the value to the attribute as a string (PutForwards=value).
 */
#define TOKEN_LIST_MEMBER(function, kind) \
	int bind_##function##_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		UNUSED_PARAMETER(args); \
		UNUSED_PARAMETER(count); \
		return token_list_make(realm, this_value, kind, result); \
	} \
	int bind_##function##_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result) \
	{ \
		struct dom_element *element; \
		int status; \
		*result = VM_VALUE_UNDEFINED; \
		status = token_list_element_this(realm, this_value, kind, &element); \
		if (status != 0) \
			return status; \
		return token_list_assign(realm, element, &token_list_kinds[kind], args, count); \
	}

TOKEN_LIST_MEMBER(sandbox_list, TOKEN_LIST_SANDBOX)
TOKEN_LIST_MEMBER(link_rel_list, TOKEN_LIST_REL_LINK)
TOKEN_LIST_MEMBER(anchor_rel_list, TOKEN_LIST_REL_ANCHOR)
TOKEN_LIST_MEMBER(output_for_list, TOKEN_LIST_HTML_FOR)
TOKEN_LIST_MEMBER(script_blocking, TOKEN_LIST_BLOCKING)

/*
 * Gives the DOMStringMap of an element's data-* attributes (dataset), whose
 * names follow the element's attributes, the same object each time: the
 * element keeps it once made, and it keeps the element's object.
 */
int
bind_dataset(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct vm_object *map;
	struct vm_object *prototype;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);

	/* The element. */
	status = query_element_this(realm, this_value, &element);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The element gives the same map every time. */
	if (element->dataset_map != NULL) {
		*result = vm_value_newest(vm_value_cell(element->dataset_map));
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The prototype of the realm of the element's document, whichever realm's getter reads first. */
	window = bind_window_of(realm);
	status = bind_interface_prototype(window, element->node.document, BIND_DOM_STRING_MAP, &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The map, which keeps the element's object. */
	map = vm_object_create(realm->heap, prototype);
	if (map == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	map->kind = VM_KIND_PLATFORM;
	map->internal = this_value;
	map->native_operations = &string_map_native;

	/* The element keeps it. */
	element->dataset_map = map;
	dom_node_barrier(&element->node, map);

	/* Succeeded: the map. */
	*result = vm_value_cell(map);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Finds the first match, or every match, of a selector list among the
 * descendants of a document, fragment or element.
 */
static int
query_find(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	int all,
	vm_value *result)
{
	struct bind_window *window;
	struct css_engine *engine;
	const struct css_query *query;
	struct wb_vector found;
	struct dom_node *root;
	struct dom_node *walk;
	const char *method;
	int owned;
	int status;

	/* The node whose descendants are searched. */
	window = bind_window_of(realm);
	status = query_root(realm, this_value, &root);
	if (status != 0)
		return status;

	/* Selects the receiver's owner rather than the borrowed method's realm (a template's contents, that of the document they are for). */
	if (bind_document_window(root->document) != NULL)
		window = bind_document_window(root->document);

	/* Parses or looks up the selector list and readies the engine. */
	method = "querySelector";
	if (all)
		method = "querySelectorAll";
	status = query_prepare(realm, window, root, args, count, method, &engine, &query, &owned);
	if (status != 0)
		return status;

	/* An element's query has the element as :scope. */
	if (engine != NULL && root->type == DOM_ELEMENT)
		css_engine_query_scope(engine, (struct dom_element *)root);

	/* The matches querySelectorAll collects; no script runs while they are found. */
	wb_vector_init(&found, sizeof(struct dom_node *));

	/* Walks root's descendants in tree order; without an engine nothing matches. */
	walk = NULL;
	if (engine != NULL) {
		if (all) {
			status = css_engine_query_all(engine, root, query, &found);
			if (status != 0) {
				wb_vector_release(&found);
				if (owned)
					css_query_destroy((struct css_query *)query);
				css_engine_query_scope(engine, NULL);
				return status;
			}
		} else {
			walk = css_engine_query_first(engine, root, query);
		}
	}

	/* The list is done with. */
	if (owned)
		css_query_destroy((struct css_query *)query);
	if (engine != NULL)
		css_engine_query_scope(engine, NULL);

	/* querySelectorAll's list. */
	if (all) {
		status = bind_static_node_list(realm, root, (struct dom_node *const *)found.items, found.count, result);
		wb_vector_release(&found);
		return status;
	}
	wb_vector_release(&found);

	/* Succeeded: querySelector's element, or null. */
	status = bind_wrap_or_null(window, walk, result);
	if (status != 0)
		return status;
	return 0;
}

/* Encodes shadow-tree membership and quirks mode into the selector cache key. */
static uint32_t
query_context_flags(
	const struct dom_node *root)
{
	struct dom_shadow_root *shadow;
	uint32_t flags;

	/* Separates shadow-root queries from document queries and quirks modes. */
	flags = 0U;
	shadow = dom_shadow_of(root);
	if (shadow != NULL)
		flags |= 1U;

	/* Includes the document's quirks mode when the node belongs to a document. */
	if (root->document != NULL)
		flags |= ((uint32_t)root->document->quirks & 0x3U) << 1;

	/* Succeeded: reports the cache context key bits. */
	return flags;
}

/*
 * Parses or looks up a script's selector list and readies the style engine.
 * Throws a SyntaxError DOMException on invalid selectors.  When *owned is 1,
 * the caller must free *query with css_query_destroy.
 */
static int
query_prepare(
	struct vm_realm *realm,
	struct bind_window *window,
	const struct dom_node *root,
	const vm_value *args,
	unsigned count,
	const char *method,
	struct css_engine **engine,
	const struct css_query **query,
	int *owned)
{
	struct vm_string *text;
	struct vm_cell *text_root;
	struct css_query *parsed_owned;
	struct wb_units units;
	struct wb_buffer message;
	const char *interface;
	uint32_t flags;
	unsigned states;
	int quirks;
	int cached;
	char refusal[120];
	int status;

	/* The interface the errors name. */
	interface = "Element";
	if (root->type == DOM_DOCUMENT)
		interface = "Document";
	if (root->type == DOM_DOCUMENT_FRAGMENT)
		interface = "DocumentFragment";

	/* The selector list is required (undefined is the selector "undefined"). */
	if (count == 0) {
		snprintf(refusal, sizeof(refusal), "Failed to execute '%s' on '%s': 1 argument required, but only 0 present.", method, interface);
		status = vm_throw_type_error(realm, refusal);
		return status;
	}

	/* Converts the selector argument to a string first to preserve JS evaluation order. */
	status = bind_to_string(realm, args[0], &text);
	if (status != 0)
		return status;
	text_root = &text->cell;
	status = vm_heap_add_root(realm->heap, &text_root);
	if (status != 0)
		return status;

	/* Obtains the window's selector engine (NULL when the host has none). */
	*engine = NULL;
	if (window->host.selector_engine == NULL) {
		status = bind_style_context_query_engine(window, engine);
		if (status != 0) {
			vm_heap_remove_root(realm->heap, &text_root);
			return status;
		}
	} else {
		*engine = window->host.selector_engine(window->host.context);
		if (*engine == NULL) {
			vm_heap_remove_root(realm->heap, &text_root);
			return ENOMEM;
		}
	}

	/* Looks up or parses through the engine's 64-entry cache when an engine exists and length fits the cap. */
	text = (struct vm_string *)text_root;
	cached = 0;
	*owned = 0;
	quirks = root->document != NULL && root->document->quirks == DOM_QUIRKS;
	if (*engine != NULL && text->length <= QUERY_CACHE_MAX_LENGTH) {
		flags = query_context_flags(root);
		status = css_engine_query_parse(*engine, text, flags, quirks, query, &cached);
	} else {
		wb_units_init(&units);
		status = vm_string_append_units(text, &units);
		if (status == 0) {
			parsed_owned = NULL;
			status = css_query_parse_quirks(realm->heap, units.data, units.length, quirks, &parsed_owned);
			*query = parsed_owned;
			*owned = 1;
		}
		wb_units_release(&units);
	}

	/* Formats and throws SyntaxError on invalid selectors (reloads text after any GC). */
	text = (struct vm_string *)text_root;
	if (status == EINVAL) {
		wb_buffer_init(&message);
		status = wb_buffer_printf(&message, "Failed to execute '%s' on '%s': ", method, interface);
		if (status == 0 && text->length == 0)
			status = wb_buffer_append_string(&message, "The provided selector is empty.");
		if (status == 0 && text->length != 0) {
			status = wb_buffer_append_string(&message, "'");
			if (status == 0)
				status = vm_string_to_utf8(text, &message);
			if (status == 0)
				status = wb_buffer_append_string(&message, "' is not a valid selector.");
		}
		if (status != 0) {
			wb_buffer_release(&message);
			vm_heap_remove_root(realm->heap, &text_root);
			return status;
		}
		status = bind_throw_dom(realm, "SyntaxError", wb_buffer_string(&message));
		wb_buffer_release(&message);
		vm_heap_remove_root(realm->heap, &text_root);
		return status;
	}
	vm_heap_remove_root(realm->heap, &text_root);
	if (status != 0)
		return status;

	/* Without an engine, nothing can match; the caller still frees an owned query. */
	if (*engine == NULL)
		return 0;

	/* Settles user interaction states only when the selector list asks for them. */
	states = css_engine_query_user_states(*query);
	if (states != 0U && window->host.user_states_settle != NULL)
		window->host.user_states_settle(window->host.context);

	/* Clears the split-class cache after a fresh parse, or enforces the cap on a cache hit. */
	if (!cached) {
		css_engine_query_begin(*engine);
	} else {
		css_engine_query_reuse(*engine);
	}

	/* Succeeded: the engine and selector list are ready for matching. */
	return 0;
}

/* Finds the document, fragment or element a query method's this value stands for. */
static int
query_root(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_node **root)
{
	struct dom_node *node;
	int status;

	/* The node, which must be one of the three. */
	*root = NULL;
	node = bind_node_of(this_value);
	if (node == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A node of another kind has no descendants to search. */
	if (node->type != DOM_DOCUMENT &&
	    node->type != DOM_DOCUMENT_FRAGMENT &&
	    node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the root. */
	*root = node;
	return 0;
}

/* Finds the element a method's this value stands for, throwing a TypeError otherwise. */
static int
query_element_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element)
{
	struct dom_node *node;
	int status;

	/* The node, which must be an element. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the element. */
	*element = (struct dom_element *)node;
	return 0;
}

/* Tells whether a unit is ASCII whitespace, which separates the words of an attribute. */
static int
token_list_space(
	uint16_t unit)
{
	/* The five whitespace units. */
	return unit == 0x20U || unit == 0x09U || unit == 0x0aU || unit == 0x0cU || unit == 0x0dU;
}

/* Finds the next word of a unit text from a place: its start and end, or none when the text is used up. */
static int
token_list_next(
	const struct wb_units *units,
	size_t *at,
	size_t *start,
	size_t *end)
{
	size_t index;

	/* Skips the whitespace before the word. */
	index = *at;
	while (index < units->length && token_list_space(units->data[index]))
		index++;
	if (index >= units->length) {
		*at = index;
		return 0;
	}

	/* The word runs to the next whitespace. */
	*start = index;
	while (index < units->length && !token_list_space(units->data[index]))
		index++;
	*end = index;
	*at = index;

	/* Succeeded: a word. */
	return 1;
}

/* Tells whether the word at a place equals one of the words before it. */
static int
token_list_seen(
	const struct wb_units *units,
	size_t start,
	size_t end)
{
	size_t at;
	size_t other_start;
	size_t other_end;
	int found;

	/* Each earlier word against this one. */
	at = 0;
	for (;;) {
		found = token_list_next(units, &at, &other_start, &other_end);
		if (!found || other_start >= start)
			return 0;
		if (other_end - other_start == end - start && memcmp(&units->data[other_start], &units->data[start], (end - start) * sizeof(units->data[0])) == 0)
			return 1;
	}
}

/*
 * Reads the words of a list's attribute without a realm: the number of
 * different words in order, and the word at an index when it is asked for
 * (word is NULL to only count).  The word is left NULL when the index is
 * past the words.
 */
static int
token_list_word(
	const struct vm_object *list,
	uint32_t index,
	struct vm_string **word,
	uint32_t *count)
{
	struct dom_node *node;
	struct vm_string *value;
	struct wb_units units;
	size_t at;
	size_t start;
	size_t end;
	uint32_t number;
	int found;
	int status;

	/* The object in use: the caller may have one that was replaced. */
	list = vm_const_object_now(list);

	/* No words unless the list is over an element and a known kind. */
	*count = 0;
	if (word != NULL)
		*word = NULL;
	node = bind_node_of(list->internal);
	if (node == NULL || node->type != DOM_ELEMENT || list->reserved >= TOKEN_LIST_KINDS)
		return 0;
	value = dom_attribute_ascii((const struct dom_element *)node, token_list_kinds[list->reserved].attribute);
	if (value == NULL)
		return 0;

	/* The attribute's units. */
	wb_units_init(&units);
	status = vm_string_append_units(value, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* Each word that no earlier word equals counts. */
	at = 0;
	number = 0;
	for (;;) {
		found = token_list_next(&units, &at, &start, &end);
		if (!found)
			break;
		if (token_list_seen(&units, start, end))
			continue;
		if (word != NULL && number == index) {
			*word = vm_atom_from_units(node->document->heap, &units.data[start], end - start);
			if (*word == NULL) {
				wb_units_release(&units);
				return ENOMEM;
			}
		}
		if (number == UINT32_MAX) {
			wb_units_release(&units);
			return EOVERFLOW;
		}
		number++;
	}
	wb_units_release(&units);

	/* Succeeded: the count. */
	*count = number;
	return 0;
}

/* Supplies the read-only entry of an index that has a word, and leaves every other key to ordinary storage. */
static int
token_list_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct vm_string *word;
	uint32_t index;
	uint32_t count;
	int is_index;
	int status;

	/* Only an index is a word's. */
	is_index = bind_legacy_index_key(key, &index);
	if (!is_index)
		return 0;

	/* No word at the index: the ordinary storage decides. */
	status = token_list_word(object, index, &word, &count);
	if (status != 0)
		return -status;
	if (word == NULL)
		return 0;

	/* Succeeded: the word, as an entry that is not writable. */
	property->temporary = vm_value_cell(word);
	property->holder = object;
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE;
	return 1;
}

/* Lists the indices of the words before the ordinary keys. */
static int
token_list_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	vm_value key;
	char text[11];
	uint32_t index;
	uint32_t count;
	int status;

	/* The number of words. */
	status = token_list_word(object, 0, NULL, &count);
	if (status != 0)
		return status;

	/* Each index as the key a script's access gives it. */
	for (index = 0; index < count; index++) {
		if (index <= INT32_MAX) {
			key = vm_value_int32((int32_t)index);
		} else {
			snprintf(text, sizeof(text), "%u", (unsigned)index);
			key = vm_key_from_ascii(heap, text);
			if (key == VM_VALUE_EMPTY)
				return ENOMEM;
		}
		status = wb_vector_push(keys, &key);
		if (status != 0)
			return status;
	}

	/* Succeeded: the keys. */
	return 0;
}

/* Refuses to define an index, which has no setter, and leaves every other key ordinary. */
static int
token_list_define(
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

/* Keeps the indices of words, and removes nothing at the other indices. */
static int
token_list_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	struct vm_string *word;
	uint32_t index;
	uint32_t count;
	int is_index;
	int status;

	UNUSED_PARAMETER(heap);

	/* Every other key is deleted as an ordinary property. */
	*handled = 0;
	*deleted = 1;
	is_index = bind_legacy_index_key(key, &index);
	if (!is_index)
		return 0;

	/* An index with a word stays; one without succeeds. */
	*handled = 1;
	status = token_list_word(object, index, &word, &count);
	if (status != 0)
		return status;
	if (word != NULL)
		*deleted = 0;
	return 0;
}

/* Refuses to seal a list, as a platform object whose indices follow its attribute. */
static int
token_list_prevent_extensions(
	struct vm_object *object,
	int *allowed)
{
	UNUSED_PARAMETER(object);

	/* Refused before any state changes. */
	*allowed = 0;
	return 0;
}

/* Finds the element of the DOMTokenList a method's this value stands for. */
static int
token_list_element(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element,
	const struct token_list_kind **kind)
{
	struct vm_object *object;
	struct dom_node *node;
	int is_object;
	int status;

	/* A platform object with the list's prototype. */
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

	/* Its element's object. */
	node = bind_node_of(object->internal);
	if (node == NULL || node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The kind the list was made with. */
	if (object->reserved >= TOKEN_LIST_KINDS) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the element and the kind. */
	*element = (struct dom_element *)node;
	*kind = &token_list_kinds[object->reserved];
	return 0;
}

/* Reads an element's attribute words into a new array, each once, in order. */
static int
token_list_read(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct token_list_kind *kind,
	struct vm_object **tokens)
{
	struct dom_attribute *attribute;
	vm_value words;
	vm_value unique;
	struct vm_cell *roots[2];
	struct vm_string *attribute_atom;
	vm_value word;
	uint32_t index;
	uint32_t found;
	unsigned registered;
	unsigned slot;
	int present;
	struct vm_object *made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &unique);
	vm_pin_local(realm->heap, &words);

	/* The words of the attribute, when there is one. */
	roots[0] = NULL;
	roots[1] = NULL;
	registered = 0;
	for (slot = 0; slot < 2U; slot++) {
		status = vm_heap_add_root(realm->heap, &roots[slot]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The first array retains all parsed words while the unique set is built. */
	status = bind_array_create(realm, &made);
	if (status != 0)
		goto cleanup;
	words = vm_value_cell(made);
	roots[0] = vm_value_as_cell(words);
	attribute_atom = vm_atom_from_ascii(realm->heap, kind->attribute);
	if (attribute_atom == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Existing class text supplies the words to split. */
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, attribute_atom);
	if (attribute != NULL) {
		status = bind_split_classes(realm, attribute->value, vm_object_of(words));
		if (status != 0)
			goto cleanup;
	}

	/* The set: each word once, where it first appears. */
	status = bind_array_create(realm, &made);
	if (status != 0)
		goto cleanup;
	unique = vm_value_cell(made);
	roots[1] = vm_value_as_cell(unique);
	for (index = 0; index < vm_object_now(vm_object_of(words))->length; index++) {
		word = vm_object_elements(vm_object_now(vm_object_of(words)))[index];
		present = token_list_index(vm_object_of(unique), vm_text_of(word), &found);
		if (present)
			continue;

		/* A word not seen before. */
		status = token_list_append(realm, vm_object_of(unique), word);
		if (status != 0)
			goto cleanup;
	}

	/* Succeeded: the set. */
	*tokens = vm_object_now(vm_object_of(unique));

cleanup:
	/* The caller receives the completed set after temporary roots end. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	/* Return the parser or allocation result after releasing the roots. */
	return status;
}

/* Writes a set of words to an element's attribute, separated by spaces. */
static int
token_list_write(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct token_list_kind *kind,
	struct vm_object *tokens)
{
	static const uint16_t space = 0x20U;
	struct vm_string *attribute_atom;
	struct vm_string *value;
	struct vm_cell *roots[2];
	struct wb_units units;
	uint32_t index;
	unsigned registered;
	unsigned slot;
	int status;

	/* The object in use: the caller may have one that was replaced. */
	tokens = vm_object_now(tokens);

	/* The words joined by single spaces. */
	roots[0] = &tokens->cell;
	roots[1] = NULL;
	registered = 0;
	for (slot = 0; slot < 2U; slot++) {
		status = vm_heap_add_root(realm->heap, &roots[slot]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* Copy the rooted words into independent UTF16 storage. */
	wb_units_init(&units);
	status = 0;
	for (index = 0; index < tokens->length && status == 0; index++) {
		if (index > 0)
			status = wb_units_append(&units, &space, 1);
		if (status == 0)
			status = vm_text_append_units(vm_text_of(vm_object_elements(vm_object_now(tokens))[index]), &units);
	}

	/* A text that could not grow. */
	if (status != 0) {
		wb_units_release(&units);
		goto cleanup;
	}

	/* The attribute's new value. */
	value = vm_string_fixed_units(realm->heap, units.data, units.length);
	wb_units_release(&units);
	if (value == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Retain the new string through atom lookup and attribute publication. */
	roots[1] = &value->cell;

	/* The attribute takes it. */
	attribute_atom = vm_atom_from_ascii(realm->heap, kind->attribute);
	if (attribute_atom == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Publish the joined text on its owner element. */
	status = dom_element_set_attribute(element, attribute_atom, value);

cleanup:
	/* A completed attribute owns the value after these temporary roots end. */
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* An error leaves the old attribute untouched. */
	if (status != 0)
		return status;

	/* Succeeded: the attribute holds the set. */
	return 0;
}

/* Tells whether a set holds a word, and where. */
static int
token_list_index(
	const struct vm_object *tokens,
	const struct vm_text *token,
	uint32_t *index)
{
	const struct vm_text *word;
	uint32_t at;
	int same;

	/* The object in use: the caller may have one that was replaced. */
	tokens = vm_const_object_now(tokens);

	/* Compares each word. */
	for (at = 0; at < tokens->length; at++) {
		word = vm_text_of(vm_object_elements(tokens)[at]);
		same = vm_text_equal(word, token);
		if (same) {
			*index = at;
			return 1;
		}
	}

	/* Succeeded: the set does not hold it. */
	return 0;
}

/* Appends a word to a set. */
static int
token_list_append(
	struct vm_realm *realm,
	struct vm_object *tokens,
	vm_value token)
{
	int status;

	/* The object in use: the caller may have one that was replaced. */
	tokens = vm_object_now(tokens);

	/* Appends the word at the end of the array. */
	status = vm_object_define(realm->heap, tokens, vm_value_int32((int32_t)tokens->length), token, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the word is in the set. */
	return 0;
}

/* Removes the word at a place of a set, moving the ones after it down. */
static int
token_list_remove_at(
	struct vm_realm *realm,
	struct vm_object *tokens,
	uint32_t index)
{
	struct vm_cell *root;
	uint32_t at;
	int status;

	/* The object in use: the caller may have one that was replaced. */
	tokens = vm_object_now(tokens);

	/* Each later word one place down. */
	root = &tokens->cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	for (at = index; at + 1U < tokens->length; at++)
		vm_object_elements(tokens)[at] = vm_object_elements(tokens)[at + 1U];
	if (index + 1U < tokens->length)
		vm_write_range(realm->heap, tokens, vm_object_elements(tokens) + index, tokens->length - 1U - index);

	/* The set is one shorter. */
	status = vm_array_set_length(realm->heap, tokens, vm_object_now(tokens)->length - 1U);
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Succeeded: the word is gone. */
	return 0;
}

/*
 * Reads a token argument: an empty one throws a SyntaxError, and one with
 * ASCII whitespace an InvalidCharacterError.
 */
static int
token_list_token(
	struct vm_realm *realm,
	vm_value value,
	vm_value *token)
{
	const struct vm_text *text;
	size_t length;
	size_t index;
	uint16_t unit;
	int space;
	int status;

	/* The string. */
	status = bind_value_to_string(realm, value, token);
	if (status != 0)
		return status;

	/* An empty token is not one. */
	text = vm_text_of(*token);
	length = vm_text_length(text);
	if (length == 0U) {
		status = bind_throw_dom(realm, "SyntaxError", "A token cannot be the empty string.");
		return status;
	}

	/* Nor is one with whitespace in it. */
	for (index = 0; index < length; index++) {
		unit = vm_text_at(text, index);
		space = query_is_space(unit);
		if (space) {
			status = bind_throw_dom(realm, "InvalidCharacterError", "A token cannot contain HTML whitespace.");
			return status;
		}
	}

	/* Succeeded: the token. */
	return 0;
}

/* Reports how many words the set has (length). */
static int
token_list_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct token_list_kind *kind;
	struct vm_object *tokens;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element's set. */
	status = token_list_element(realm, this_value, &element, &kind);
	if (status != 0)
		return status;
	status = token_list_read(realm, element, kind, &tokens);
	if (status != 0)
		return status;

	/* Succeeded: its size. */
	*result = vm_value_int32((int32_t)tokens->length);
	return 0;
}

/* Reports the list's attribute value, or the empty string (value and toString). */
static int
token_list_value_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct token_list_kind *kind;
	struct dom_attribute *attribute;
	struct vm_string *attribute_atom;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element and its attribute. */
	status = token_list_element(realm, this_value, &element, &kind);
	if (status != 0)
		return status;
	attribute_atom = vm_atom_from_ascii(realm->heap, kind->attribute);
	if (attribute_atom == NULL)
		return ENOMEM;
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, attribute_atom);

	/* No attribute is the empty string. */
	if (attribute == NULL) {
		status = bind_string(realm, "", result);
		return status;
	}

	/* Succeeded: the value as it is. */
	*result = vm_value_cell(attribute->value);
	return 0;
}

/* Sets an element's attribute to a value's string, as it is. */
static int
token_list_assign(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct token_list_kind *kind,
	const vm_value *args,
	unsigned count)
{
	struct vm_string *attribute_atom;
	struct vm_string *value;
	struct vm_cell *value_root;
	int status;

	/* The new value. */
	status = bind_to_string(realm, js_argument(args, count, 0), &value);
	if (status != 0)
		return status;
	value_root = &value->cell;
	status = vm_heap_add_root(realm->heap, &value_root);
	if (status != 0)
		return status;

	/* The attribute takes it as it is. */
	attribute_atom = vm_atom_from_ascii(realm->heap, kind->attribute);
	if (attribute_atom == NULL) {
		vm_heap_remove_root(realm->heap, &value_root);
		return ENOMEM;
	}

	/* The value remains protected until the element accepts it. */
	status = dom_element_set_attribute(element, attribute_atom, value);
	vm_heap_remove_root(realm->heap, &value_root);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Sets the list's attribute to a value's string (value). */
static int
token_list_value_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct token_list_kind *kind;
	int status;

	/* The element, and the attribute takes the value. */
	*result = VM_VALUE_UNDEFINED;
	status = token_list_element(realm, this_value, &element, &kind);
	if (status != 0)
		return status;
	status = token_list_assign(realm, element, kind, args, count);
	return status;
}

/* Tells whether a token is one of a table's, comparing it as ASCII lower case. */
static int
token_list_supported(
	const struct vm_string *token,
	const char *name)
{
	size_t index;
	uint16_t unit;

	/* Each unit of the token against the name's. */
	for (index = 0; index < token->length; index++) {
		unit = vm_string_at(token, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (name[index] == '\0' || (uint16_t)(unsigned char)name[index] != unit)
			return 0;
	}

	/* Succeeded: it matches when the name ends there too. */
	return name[index] == '\0';
}

/* Tells whether a token is one the list's attribute supports (supports). */
static int
token_list_supports(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct token_list_kind *kind;
	struct vm_string *token;
	size_t index;
	int status;

	/* The element and the kind. */
	status = token_list_element(realm, this_value, &element, &kind);
	if (status != 0)
		return status;

	/* A list that has no supported tokens does not answer. */
	if (kind->supported == NULL) {
		status = vm_throw_type_error(realm, "Failed to execute 'supports' on 'DOMTokenList': DOMTokenList has no supported tokens.");
		return status;
	}

	/* The token, which the call must give. */
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to execute 'supports' on 'DOMTokenList': 1 argument required, but only 0 present.");
		return status;
	}
	status = bind_to_string(realm, args[0], &token);
	if (status != 0)
		return status;

	/* Whether the table has it. */
	*result = VM_VALUE_FALSE;
	for (index = 0; kind->supported[index] != NULL; index++) {
		if (token_list_supported(token, kind->supported[index])) {
			*result = VM_VALUE_TRUE;
			break;
		}
	}

	/* Succeeded: the answer. */
	return 0;
}

/* Reports the word at a place of the set, or null past its end (item). */
static int
token_list_item(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct token_list_kind *kind;
	struct vm_object *tokens;
	uint32_t index;
	int status;

	/* The element's set and the place. */
	status = token_list_element(realm, this_value, &element, &kind);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, js_argument(args, count, 0), &index);
	if (status != 0)
		return status;
	status = token_list_read(realm, element, kind, &tokens);
	if (status != 0)
		return status;

	/* A place past the end has no word. */
	if (index >= tokens->length) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: the word. */
	*result = vm_object_elements(tokens)[index];
	return 0;
}

/* Tells whether the set has a word (contains). */
static int
token_list_contains(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct token_list_kind *kind;
	struct vm_object *tokens;
	struct vm_string *token;
	struct vm_cell *token_root;
	uint32_t index;
	int present;
	int status;

	/* The element's set and the word, which is not checked. */
	status = token_list_element(realm, this_value, &element, &kind);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &token);
	if (status != 0)
		return status;
	token_root = &token->cell;
	status = vm_heap_add_root(realm->heap, &token_root);
	if (status != 0)
		return status;
	status = token_list_read(realm, element, kind, &tokens);
	if (status != 0) {
		vm_heap_remove_root(realm->heap, &token_root);
		return status;
	}

	/* Succeeded: whether it is there. */
	present = token_list_index(tokens, vm_text_of_string(token), &index);
	vm_heap_remove_root(realm->heap, &token_root);
	*result = vm_value_boolean(present);
	return 0;
}

/* Adds each argument's word the set lacks, and writes the set (add). */
static int
token_list_add(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct token_list_kind *kind;
	vm_value tokens;
	vm_value added;
	struct vm_cell *added_root;
	vm_value token;
	uint32_t index;
	unsigned argument;
	int present;
	struct vm_object *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &added);
	vm_pin_local(realm->heap, &tokens);
	vm_pin_local(realm->heap, &token);

	/* The element, and every argument checked before anything changes. */
	*result = VM_VALUE_UNDEFINED;
	status = token_list_element(realm, this_value, &element, &kind);
	if (status != 0)
		return status;
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	added = vm_value_cell(made);
	added_root = vm_value_as_cell(added);
	status = vm_heap_add_root(realm->heap, &added_root);
	if (status != 0)
		return status;
	for (argument = 0; argument < count; argument++) {
		status = token_list_token(realm, args[argument], &token);
		if (status != 0)
			goto cleanup_add;
		status = token_list_append(realm, vm_object_of(added), token);
		if (status != 0)
			goto cleanup_add;
	}

	/* The set, with each new word at its end. */
	status = token_list_read(realm, element, kind, &made);
	if (status != 0)
		goto cleanup_add;
	tokens = vm_value_cell(made);
	for (index = 0; index < vm_object_now(vm_object_of(added))->length; index++) {
		token = vm_object_elements(vm_object_now(vm_object_of(added)))[index];
		present = token_list_index(vm_object_of(tokens), vm_text_of(token), &argument);
		if (present)
			continue;

		/* A word the set lacks. */
		status = token_list_append(realm, vm_object_of(tokens), token);
		if (status != 0)
			goto cleanup_add;
	}

	/* Succeeded: the attribute holds the set. */
	status = token_list_write(realm, element, kind, vm_object_of(tokens));

cleanup_add:
	/* Every argument remains reachable until validation and mutation finish. */
	vm_heap_remove_root(realm->heap, &added_root);
	if (status != 0)
		return status;
	return 0;
}

/* Removes each argument's word from the set, and writes the set when the attribute is there (remove). */
static int
token_list_remove(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct token_list_kind *kind;
	struct dom_attribute *attribute;
	vm_value tokens;
	vm_value removed;
	struct vm_cell *removed_root;
	struct vm_cell *tokens_root;
	struct vm_string *attribute_atom;
	vm_value token;
	uint32_t index;
	uint32_t found;
	unsigned argument;
	int present;
	int status;
	struct vm_object *made;
	int tokens_rooted;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &removed);
	vm_pin_local(realm->heap, &tokens);
	vm_pin_local(realm->heap, &token);

	/* The element, and every argument checked before anything changes. */
	*result = VM_VALUE_UNDEFINED;
	status = token_list_element(realm, this_value, &element, &kind);
	if (status != 0)
		return status;
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	removed = vm_value_cell(made);
	removed_root = vm_value_as_cell(removed);
	status = vm_heap_add_root(realm->heap, &removed_root);
	if (status != 0)
		return status;
	tokens_rooted = 0;
	for (argument = 0; argument < count; argument++) {
		status = token_list_token(realm, args[argument], &token);
		if (status != 0)
			goto cleanup_remove;
		status = token_list_append(realm, vm_object_of(removed), token);
		if (status != 0)
			goto cleanup_remove;
	}

	/* The set, without each word. */
	status = token_list_read(realm, element, kind, &made);
	if (status != 0)
		goto cleanup_remove;
	tokens = vm_value_cell(made);
	tokens_root = vm_value_as_cell(tokens);
	status = vm_heap_add_root(realm->heap, &tokens_root);
	if (status != 0)
		goto cleanup_remove;
	tokens_rooted = 1;
	for (index = 0; index < vm_object_now(vm_object_of(removed))->length; index++) {
		token = vm_object_elements(vm_object_now(vm_object_of(removed)))[index];
		present = token_list_index(vm_object_of(tokens), vm_text_of(token), &found);
		if (!present)
			continue;

		/* A word the set has. */
		status = token_list_remove_at(realm, vm_object_of(tokens), found);
		if (status != 0)
			goto cleanup_remove;
	}

	/* An element without the attribute and with nothing left is not given one. */
	attribute_atom = vm_atom_from_ascii(realm->heap, kind->attribute);
	if (attribute_atom == NULL) {
		status = ENOMEM;
		goto cleanup_remove;
	}

	/* Empty absent classes stay absent after removal. */
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, attribute_atom);
	if (attribute == NULL && vm_object_now(vm_object_of(tokens))->length == 0) {
		status = 0;
		goto cleanup_remove;
	}

	/* Succeeded: the attribute holds the set. */
	status = token_list_write(realm, element, kind, vm_object_of(tokens));

cleanup_remove:
	/* Every argument remains reachable until validation and mutation finish. */
	if (tokens_rooted)
		vm_heap_remove_root(realm->heap, &tokens_root);
	vm_heap_remove_root(realm->heap, &removed_root);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Adds a word the set lacks or removes one it has, or with a second
 * argument adds it when that is true and removes it when false; reports
 * whether the word is in the set afterwards (toggle).
 */
static int
token_list_toggle(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct token_list_kind *kind;
	vm_value tokens;
	vm_value token;
	uint32_t index;
	int present;
	int wanted;
	struct vm_object *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &tokens);
	vm_pin_local(realm->heap, &token);

	/* The element, the word and the set. */
	status = token_list_element(realm, this_value, &element, &kind);
	if (status != 0)
		return status;
	status = token_list_token(realm, js_argument(args, count, 0), &token);
	if (status != 0)
		return status;
	status = token_list_read(realm, element, kind, &made);
	if (status != 0)
		return status;
	tokens = vm_value_cell(made);

	/* Whether the word is wanted: the force when given, otherwise the opposite of now. */
	present = token_list_index(vm_object_of(tokens), vm_text_of(token), &index);
	wanted = 1;
	if (present)
		wanted = 0;
	if (count > 1U)
		wanted = vm_to_boolean(args[1]);

	/* Nothing to change. */
	if (wanted == present) {
		*result = vm_value_boolean(present);
		return 0;
	}

	/* Adds it, or removes it. */
	if (wanted) {
		status = token_list_append(realm, vm_object_of(tokens), token);
	} else {
		status = token_list_remove_at(realm, vm_object_of(tokens), index);
	}

	/* A change that failed. */
	if (status != 0)
		return status;

	/* The attribute holds the set. */
	status = token_list_write(realm, element, kind, vm_object_of(tokens));
	if (status != 0)
		return status;

	/* Succeeded: whether the word is there now. */
	*result = vm_value_boolean(wanted);
	return 0;
}

/*
 * Replaces a word of the set with another where it stands (the other is
 * dropped from later places); reports whether the first was there
 * (replace).
 */
static int
token_list_replace(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	const struct token_list_kind *kind;
	struct vm_object *list;
	vm_value tokens;
	vm_value old_token;
	vm_value new_token;
	uint32_t old_index;
	uint32_t new_index;
	int old_present;
	int new_present;
	struct vm_object *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &old_token);
	vm_pin_local(realm->heap, &new_token);
	vm_pin_local(realm->heap, &tokens);

	/* The element, both words and the set. */
	status = token_list_element(realm, this_value, &element, &kind);
	if (status != 0)
		return status;
	status = token_list_token(realm, js_argument(args, count, 0), &old_token);
	if (status != 0)
		return status;
	status = token_list_token(realm, js_argument(args, count, 1), &new_token);
	if (status != 0)
		return status;

	/* Read the current set after both conversions can run user code. */
	status = token_list_read(realm, element, kind, &made);
	if (status != 0)
		return status;
	tokens = vm_value_cell(made);

	/* A word the set does not have is not replaced. */
	old_present = token_list_index(vm_object_of(tokens), vm_text_of(old_token), &old_index);
	if (!old_present) {
		*result = VM_VALUE_FALSE;
		return 0;
	}

	/* The new word takes the old one's place, and leaves any later place it had. */
	new_present = token_list_index(vm_object_of(tokens), vm_text_of(new_token), &new_index);
	if (new_present && new_index < old_index) {
		/* It was already earlier: the old one just goes. */
		status = token_list_remove_at(realm, vm_object_of(tokens), old_index);
	} else {
		/* Otherwise it stands where the old one stood. */
		list = vm_object_of(tokens);
		vm_write(realm->heap, list, &vm_object_elements(list)[old_index], new_token);
		status = 0;
		if (new_present && new_index > old_index)
			status = token_list_remove_at(realm, vm_object_of(tokens), new_index);
	}

	/* A change that failed. */
	if (status != 0)
		return status;

	/* The attribute holds the set. */
	status = token_list_write(realm, element, kind, vm_object_of(tokens));
	if (status != 0)
		return status;

	/* Succeeded: the word was replaced. */
	*result = VM_VALUE_TRUE;
	return 0;
}

/* Turns a data-* attribute's name into its dataset name: the prefix gone, and each "-" before a lower-case letter gone with the letter in upper case. */
static int
string_map_name(
	struct vm_heap *heap,
	const struct vm_string *attribute,
	struct vm_string **name)
{
	struct wb_units units;
	size_t index;
	uint16_t unit;
	uint16_t next;
	int status;

	/* The characters after the prefix, turned as they are copied. */
	wb_units_init(&units);
	status = 0;
	index = QUERY_DATA_PREFIX_LENGTH;
	while (index < attribute->length && status == 0) {
		unit = vm_string_at(attribute, index);
		next = 0;
		if (index + 1U < attribute->length)
			next = vm_string_at(attribute, index + 1U);

		/* A hyphen before a lower-case letter makes the letter upper case. */
		if (unit == '-' && next >= 'a' && next <= 'z') {
			unit = (uint16_t)(next - 0x20U);
			index++;
		}

		/* The character. */
		status = wb_units_append(&units, &unit, 1);
		index++;
	}

	/* A name that could not grow. */
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* The name as a string. */
	*name = vm_string_from_units(heap, units.data, units.length);
	wb_units_release(&units);
	if (*name == NULL)
		return ENOMEM;

	/* Succeeded: the name. */
	return 0;
}

/* Finds the element a DOMStringMap stands for. */
static struct dom_element *
string_map_owner(
	const struct vm_object *map)
{
	struct dom_node *node;

	/* The object in use: the caller may have one that was replaced. */
	map = vm_const_object_now(map);

	/* The map keeps its element's object. */
	node = bind_node_of(map->internal);
	if (node == NULL || node->type != DOM_ELEMENT)
		return NULL;

	/* Succeeded: the element. */
	return (struct dom_element *)node;
}

/*
 * Turns a dataset key into its data-* attribute's name: the prefix, then
 * the key with a "-" before each upper-case letter, which turns to lower
 * case.  *named is 0 for a key that names no attribute (a symbol), and
 * *hyphen is 1 when a "-" comes before a lower-case letter.
 */
static int
string_map_units(
	vm_value key,
	struct wb_units *units,
	int *named,
	int *hyphen)
{
	struct vm_string *string;
	char text[11];
	size_t index;
	size_t length;
	uint32_t number;
	uint16_t unit;
	uint16_t next;
	int status;

	/* The prefix. */
	*named = 0;
	*hyphen = 0;
	for (index = 0; index < QUERY_DATA_PREFIX_LENGTH; index++) {
		unit = (uint16_t)(unsigned char)QUERY_DATA_PREFIX[index];
		status = wb_units_append(units, &unit, 1);
		if (status != 0)
			return status;
	}

	/* An index key is its decimal digits. */
	if (vm_value_is_array_index(key, &number)) {
		snprintf(text, sizeof(text), "%u", (unsigned)number);
		for (index = 0; text[index] != '\0'; index++) {
			unit = (uint16_t)(unsigned char)text[index];
			status = wb_units_append(units, &unit, 1);
			if (status != 0)
				return status;
		}
		*named = 1;
		return 0;
	}

	/* Symbols name no attribute. */
	if (!vm_value_is_string(key))
		return 0;

	/* Each character, turned as it is copied. */
	string = (struct vm_string *)vm_value_as_cell(key);
	length = string->length;
	for (index = 0; index < length; index++) {
		unit = vm_string_at(string, index);
		next = 0;
		if (index + 1U < length)
			next = vm_string_at(string, index + 1U);
		if (unit == '-' && next >= 'a' && next <= 'z')
			*hyphen = 1;

		/* An upper-case letter is a "-" and the letter in lower case. */
		if (unit >= 'A' && unit <= 'Z') {
			next = '-';
			status = wb_units_append(units, &next, 1);
			if (status != 0)
				return status;
			unit = (uint16_t)(unit + 0x20U);
		}
		status = wb_units_append(units, &unit, 1);
		if (status != 0)
			return status;
	}

	/* Succeeded: the attribute's name. */
	*named = 1;
	return 0;
}

/* Finds the data-* attribute without a namespace whose name is the units. */
static struct dom_attribute *
string_map_find(
	const struct dom_element *element,
	const struct wb_units *units)
{
	struct dom_attribute *attribute;
	size_t index;
	size_t at;

	/* Each attribute of no namespace, compared unit by unit. */
	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		if (attribute->ns != DOM_NS_NONE || attribute->name->length != units->length)
			continue;
		for (at = 0; at < units->length; at++) {
			if (vm_string_at(attribute->name, at) != units->data[at])
				break;
		}
		if (at == units->length)
			return attribute;
	}

	/* The element has none. */
	return NULL;
}

/* Finds the attribute a key names; NULL for a key that is no dataset name. */
static int
string_map_lookup(
	struct vm_object *object,
	vm_value key,
	struct dom_element **element,
	struct dom_attribute **attribute)
{
	struct wb_units units;
	int named;
	int hyphen;
	int status;

	/* The element. */
	*attribute = NULL;
	*element = string_map_owner(object);
	if (*element == NULL)
		return 0;

	/* The attribute's name; a "-" before a lower-case letter is in no dataset name. */
	wb_units_init(&units);
	status = string_map_units(key, &units, &named, &hyphen);
	if (status == 0 && named && !hyphen)
		*attribute = string_map_find(*element, &units);
	wb_units_release(&units);
	return status;
}

/* Supplies a data-* attribute's value as the entry of its dataset name. */
static int
string_map_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct dom_element *element;
	struct dom_attribute *attribute;
	int status;

	/* The attribute, or the ordinary storage. */
	status = string_map_lookup(object, key, &element, &attribute);
	if (status != 0)
		return -status;
	if (attribute == NULL)
		return 0;

	/* Succeeded: its value, as a writable entry. */
	property->temporary = vm_value_cell(attribute->value);
	property->holder = object;
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE;
	return 1;
}

/* Lists the dataset names of the data-* attributes in the attributes' order. */
static int
string_map_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	struct dom_element *element;
	struct dom_attribute *attribute;
	struct vm_string *name;
	struct vm_cell *root;
	vm_value key;
	size_t index;
	size_t at;
	uint16_t unit;
	int upper;
	int status;

	/* No names without an element. */
	element = string_map_owner(object);
	if (element == NULL)
		return 0;

	/* Each data-* attribute of no namespace whose name has no upper-case letter. */
	for (index = 0; index < element->attribute_count; index++) {
		attribute = &element->attributes[index];
		if (attribute->ns != DOM_NS_NONE || !query_has_prefix(attribute->name, QUERY_DATA_PREFIX))
			continue;
		upper = 0;
		for (at = 0; at < attribute->name->length; at++) {
			unit = vm_string_at(attribute->name, at);
			if (unit >= 'A' && unit <= 'Z')
				upper = 1;
		}
		if (upper)
			continue;

		/* The key is made while the name is kept alive. */
		status = string_map_name(heap, attribute->name, &name);
		if (status != 0)
			return status;
		root = &name->cell;
		status = vm_heap_add_root(heap, &root);
		if (status != 0)
			return status;
		status = vm_key_from_string(heap, name, &key);
		vm_heap_remove_root(heap, &root);
		if (status != 0)
			return status;
		status = wb_vector_push(keys, &key);
		if (status != 0)
			return status;
	}

	/* Succeeded: symbols are appended by the VM afterward. */
	return 0;
}

/* Sets the data-* attribute a key names to a value's string (the named setter). */
static int
string_map_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	struct dom_element *element;
	struct vm_string *name;
	struct vm_string *value;
	struct vm_cell *roots[2];
	struct vm_heap *heap;
	struct wb_units units;
	vm_value given;
	int named;
	int hyphen;
	int status;

	/* Symbols stay ordinary. */
	*handled = 0;
	*done = 0;
	element = string_map_owner(object);
	if (element == NULL)
		return 0;
	wb_units_init(&units);
	status = string_map_units(key, &units, &named, &hyphen);
	if (status != 0 || !named) {
		wb_units_release(&units);
		return status;
	}

	/* An accessor is refused, as a name without a setter is. */
	*handled = 1;
	if ((descriptor->has & (VM_HAS_GET | VM_HAS_SET)) != 0U) {
		wb_units_release(&units);
		return 0;
	}

	/* A "-" before a lower-case letter is a SyntaxError. */
	if (hyphen) {
		wb_units_release(&units);
		if (realm == NULL)
			return 0;
		return bind_throw_dom(realm, "SyntaxError", "The dataset name must not have a '-' before a lower-case letter.");
	}

	/* The attribute's name as an atom, which must be a valid name. */
	heap = element->node.document->heap;
	name = vm_atom_from_units(heap, units.data, units.length);
	wb_units_release(&units);
	if (name == NULL)
		return ENOMEM;
	if (!bind_attribute_local_name_valid(name)) {
		if (realm == NULL)
			return 0;
		return bind_throw_dom(realm, "InvalidCharacterError", "The dataset name is not a valid attribute name.");
	}
	roots[0] = &name->cell;
	status = vm_heap_add_root(heap, &roots[0]);
	if (status != 0)
		return status;

	/* The value's string; without a realm only a string converts. */
	given = VM_VALUE_UNDEFINED;
	if ((descriptor->has & VM_HAS_VALUE) != 0U)
		given = descriptor->value;
	if (realm != NULL) {
		status = bind_to_string(realm, given, &value);
		if (status != 0) {
			vm_heap_remove_root(heap, &roots[0]);
			return status;
		}
	} else if (vm_value_is_string(given)) {
		value = vm_string_fix(heap, given);
		if (value == NULL) {
			vm_heap_remove_root(heap, &roots[0]);
			return ENOMEM;
		}
	} else {
		vm_heap_remove_root(heap, &roots[0]);
		return 0;
	}
	roots[1] = &value->cell;
	status = vm_heap_add_root(heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(heap, &roots[0]);
		return status;
	}

	/* The attribute takes it. */
	status = dom_element_set_attribute(element, name, value);
	vm_heap_remove_root(heap, &roots[1]);
	vm_heap_remove_root(heap, &roots[0]);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	*done = 1;
	return 0;
}

/* Removes the data-* attribute a dataset name names (the named deleter); other keys are ordinary. */
static int
string_map_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	struct dom_element *element;
	struct dom_attribute *attribute;
	struct vm_string *name;
	int status;

	/* A key that names no attribute is ordinary. */
	*handled = 0;
	*deleted = 1;
	status = string_map_lookup(object, key, &element, &attribute);
	if (status != 0 || attribute == NULL)
		return status;

	/* The attribute goes. */
	*handled = 1;
	name = vm_string_fix(heap, vm_value_cell(attribute->name));
	if (name == NULL)
		return ENOMEM;
	status = dom_element_remove_attribute(element, name);
	if (status != 0)
		return status;

	/* Succeeded: the name is gone. */
	return 0;
}

/* Refuses to seal a map, whose names follow its element's attributes. */
static int
string_map_prevent_extensions(
	struct vm_object *object,
	int *allowed)
{
	UNUSED_PARAMETER(object);

	/* Refused before any state changes. */
	*allowed = 0;
	return 0;
}

/* Tells whether a character is ASCII whitespace (space, tab, line feed, form feed, carriage return). */
static int
query_is_space(
	uint16_t unit)
{
	/* The five characters. */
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

/* Tells whether a string starts with ASCII characters. */
static int
query_has_prefix(
	const struct vm_string *string,
	const char *ascii)
{
	size_t index;
	size_t length;
	uint16_t unit;

	/* A string shorter than the prefix cannot start with it. */
	length = strlen(ascii);
	if (string->length < length)
		return 0;

	/* Each character of the prefix. */
	for (index = 0; ascii[index] != '\0'; index++) {
		unit = vm_string_at(string, index);
		if (unit != (uint16_t)(unsigned char)ascii[index])
			return 0;
	}

	/* Succeeded: the string starts with it. */
	return 1;
}
