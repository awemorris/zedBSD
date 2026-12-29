/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Owns traced inline CSS sources independently of primary or managed-child C engines.
 *
 * The sheet of an @import rule is made here too: a child of the sheet that holds the rule, with a rule model of its own, so
 * that reading and writing it is decided by its own clean flag (the host's answer for the document that asks).
 */

#include "bind/internal.h"
#include "css/css.h"
#include "net/net.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>


#if VM_HEAP_NEW
_Static_assert(offsetof(struct bind_style_sheet, cell) == offsetof(struct vm_native, cell),
	       "bind_style_sheet cell matches vm_native");
_Static_assert(offsetof(struct bind_style_sheet, native_object) == offsetof(struct vm_native, object),
	       "bind_style_sheet native_object matches vm_native");
#endif

static int sheet_original(struct dom_element *element, struct wb_units *units);
static int sheet_import_signature(const struct css_rule_model *model, struct wb_units *out);
static int sheet_imports_changed(struct bind_style_sheet *sheet);
static void sheet_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void sheet_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void sheet_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static int sheet_link_state(struct dom_element *element, struct bind_link_state *state);
static int sheet_link_href(struct dom_element *element, struct vm_string **out);
static int sheet_link_get(struct dom_element *element, struct bind_style_sheet **sheet);
static int sheet_model_of_state(struct vm_heap *heap, const struct bind_link_state *state, struct css_rule_model **model, char **location);
static struct bind_style_sheet *sheet_import_find(const struct bind_style_sheet *parent, uint32_t rule);
static int sheet_import_ask(struct dom_document *document, struct bind_style_sheet *parent, uint32_t rule, const char *url, struct bind_style_sheet **sheet);
static int sheet_import_build(struct dom_document *document, struct bind_style_sheet *parent, uint32_t rule, const struct bind_link_state *state, const struct wb_buffer *href, struct bind_style_sheet **sheet);

#if VM_HEAP_NEW
/* This shared native body class owns traced state storage without registering a permanent root; <style>, <link> and @import sheets share it. */
static const struct vm_native_class sheet_class = {
	{ "inline-style-source", sheet_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	sheet_finalize_native,
	NULL,
	0U
};
#else
/* This descriptor owns traced state storage without registering a permanent root; <style> and <link> sheets share it. */
static const struct vm_cell_type sheet_type = { "inline-style-source", sheet_trace, sheet_finalize, VM_CELL_FIXED };
#endif

/*
 * Obtains the actual current source state of a connected HTML style element.
 */
int
bind_style_sheet_get(
	struct dom_element *element,
	struct bind_style_sheet **sheet)
{
	struct vm_heap *heap;
	struct vm_cell *root;
	struct bind_style_sheet *made;
	struct css_rule_model *model;
	struct wb_units units;
	struct wb_units signature;
	int same;
	int connected;
	int error;

	/* Only genuine connected HTML style elements can have a current inline source. */
	*sheet = NULL;
	if (element == NULL || (element->ns != DOM_NS_HTML && element->ns != DOM_NS_SVG))
		return 0;
	same = vm_string_equal_ascii(element->local_name, "style");
	if (!same || !bind_style_type_css(element))
		return 0;
	connected = dom_is_connected(&element->node) || element->constructed_sheet;
	if (!connected)
		return 0;

	/* A style element refused or awaiting initial Content-Security-Policy judgment has no sheet and drops any prior one. */
	if ((element->node.flags & (DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING)) != 0U) {
		element->style_sheet = NULL;
		return 0;
	}

	/* DOM-driven child and connection changes already retired any previous current identity. */
	if (element->style_sheet != NULL) {
		*sheet = (struct bind_style_sheet *)element->style_sheet;
		return 0;
	}

	/* The actual owner graph survives parser atoms and state allocation even without native stack roots. */
	heap = element->node.document->heap;
	root = &element->node.cell;
	error = vm_heap_add_root(heap, &root);
	if (error != 0)
		return error;

	/* Copy the direct DOM text while its native owner remains temporarily rooted. */
	wb_units_init(&units);
	error = sheet_original(element, &units);
	if (error != 0) {
		wb_units_release(&units);
		vm_heap_remove_root(heap, &root);
		return error;
	}

	/* The pure CSS model owns copied source entries independently of these original DOM units. */
	model = NULL;
	error = css_rule_model_create(&model, heap, units.data, units.length);
	if (error != 0) {
		wb_units_release(&units);
		vm_heap_remove_root(heap, &root);
		return error;
	}

	/* Snapshots the initial active @import rules so non-import CSSOM edits preserve remembered imports. */
	wb_units_init(&signature);
	error = sheet_import_signature(model, &signature);
	if (error != 0) {
		wb_units_release(&signature);
		css_rule_model_destroy(model);
		wb_units_release(&units);
		vm_heap_remove_root(heap, &root);
		return error;
	}

	/* Allocate traced source storage only after all fallible parser work succeeded. */
#if VM_HEAP_NEW
	made = (struct bind_style_sheet *)(void *)vm_native_new(heap, &sheet_class, sizeof(*made));
#else
	made = vm_heap_alloc(heap, &sheet_type, sizeof(*made));
#endif
	if (made == NULL) {
		wb_units_release(&signature);
		css_rule_model_destroy(model);
		wb_units_release(&units);
		vm_heap_remove_root(heap, &root);
		return ENOMEM;
	}

	/* Complete native ownership before publishing the current association. */
	made->owner = element;
	made->parent = NULL;
	made->parent_rule = 0;
	wb_vector_init(&made->imports, sizeof(struct bind_style_sheet *));
	made->model = model;
	made->original = units;
	made->import_signature = signature;
	made->imports_changed = 0;

	/* Unchanged source retains the original DOM text until a native CSSOM edit is observed. */
	made->changed = 0;

	/* Wrapper identities are created lazily and are traced from this retained source state. */
	made->wrapper = NULL;
	made->rules = NULL;
	made->disabled = 0;
	made->link = 0;
	made->location = NULL;
	made->href = NULL;
	made->clean = 1;
	made->media_text = NULL;
	made->media_attribute = NULL;

	/* Publish the fully initialized source before dropping its temporary owner hold. */
	element->style_sheet = &made->cell;
	dom_node_barrier(&element->node, made);
	*sheet = made;
	vm_heap_remove_root(heap, &root);

	/* Succeeded: native owner tracing retains the current immutable source model. */
	return 0;
}

/*
 * Appends unchanged original DOM source or genuinely modified native model source for rendering.
 */
int
bind_style_sheet_source(
	struct dom_element *element,
	struct wb_units *units)
{
	struct bind_style_sheet *sheet;
	int error;

	/* A style element refused or awaiting initial Content-Security-Policy judgment contributes no rules or imports. */
	if ((element->node.flags & (DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING)) != 0U)
		return 0;

	/*
	 * A style element whose sheet no script has asked for renders its own text; the sheet and its rule model are made
	 * only when the CSSOM first reads them, and a new one would give the same text.
	 */
	if (element->style_sheet == NULL)
		return sheet_original(element, units);

	/* Rendering never borrows native model pointers beyond this synchronous copied source query. */
	error = bind_style_sheet_get(element, &sheet);
	if (error != 0)
		return error;

	/* A disabled sheet gives the page nothing. */
	if (sheet != NULL && sheet->disabled)
		return 0;

	/* Existing non-associated source handling keeps its original rendering semantics. */
	if (sheet == NULL) {
		error = sheet_original(element, units);
	} else if (sheet->changed) {
		error = css_rule_model_text(sheet->model, units);
	} else {
		error = wb_units_append(units, sheet->original.data, sheet->original.length);
	}

	/* Any source-copy failure prevents a partially updated style engine. */
	if (error != 0)
		return error;

	/* Succeeded: the existing stylesheet parser receives actual current source units. */
	return 0;
}

/*
 * Invalidates current rendering after a genuine native source-model edit without DOM mutation.
 */
void
bind_style_sheet_changed(
	struct bind_style_sheet *sheet)
{

	/* Source queries now serialize the edited native model instead of the original DOM text. */
	sheet->changed = 1;
	bind_style_sheet_note(sheet);
}

void
bind_style_sheet_note(
	struct bind_style_sheet *sheet)
{
	struct bind_style_sheet *edited;
	struct dom_element *owner;
	struct dom_node *top;
	int connected;
	int imports_changed;
	int present;

	/* Checks whether the edited sheet's own @import order or conditions changed. */
	edited = sheet;
	imports_changed = sheet_imports_changed(edited);
	if (imports_changed)
		edited->imports_changed = 1;

	/* The sheet of an @import reaches the page through the sheets that hold its rule, while they still list the rule. */
	while (sheet->parent != NULL) {
		present = css_rule_model_present(sheet->parent->model, sheet->parent_rule);
		if (!present)
			return;
		sheet = sheet->parent;
	}

	/* A saved old model can change independently without changing the owner's current association. */
	owner = sheet->owner;
	if (owner->style_sheet != &sheet->cell)
		return;

	/* Discards remembered @import decisions only when the owner's sheet changed its @import order or conditions. */
	if (edited == sheet && imports_changed)
		dom_element_reset_style_imports(owner);

	/* A constructed sheet reaches the trees that adopted it, which are not told apart: none before one did. */
	if (owner->constructed_sheet) {
		/* An adopted one reaches the whole document. */
		if (owner->sheet_adopted)
			dom_note_change(&owner->node.document->node, DOM_CHANGE_SHEETS, NULL, NULL);

		/* Nothing else is told for a constructed sheet. */
		return;
	}

	/* The sheet of a shadow tree's element, in the document or not. */
	top = dom_tree_root(&owner->node);
	if (dom_shadow_of(top) != NULL) {
		dom_note_change(top, DOM_CHANGE_SHADOW_SHEETS, NULL, NULL);
		return;
	}

	/* Detached owners must not invalidate the rendering generation of a current Document. */
	connected = dom_is_connected(&owner->node);
	if (!connected)
		return;

	/* Native cascade and layout caches observe this generation without fabricated mutation records. */
	dom_note_change(&owner->node.document->node, DOM_CHANGE_SHEETS, NULL, NULL);

	/* Succeeded: only an actual current sheet model invalidated the owner's rendering. */
	return;
}

/* Copies only direct Text children, excluding comments, descendants and template contents. */
static int
sheet_original(
	struct dom_element *element,
	struct wb_units *units)
{
	struct dom_node *child;
	struct dom_character_data *text;
	int error;

	/* Direct Text content is the same original stylesheet source the existing Page parser consumed. */
	for (child = element->node.first_child;
	     child != NULL;
	     child = child->next) {
		/* Comments and descendants are excluded from the direct stylesheet source. */
		if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
			continue;

		/* Append this direct text node without lending its owned units to the renderer. */
		text = (struct dom_character_data *)child;
		error = wb_units_append(units, text->data.data, text->data.length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the caller owns a copy of the actual original Text content. */
	return 0;
}

/* Serializes the active top-level @import rules of model so order or condition edits change the signature. */
static int
sheet_import_signature(
	const struct css_rule_model *model,
	struct wb_units *out)
{
	const uint16_t *source;
	uint16_t header[5];
	uint64_t encoded_length;
	size_t count;
	size_t index;
	size_t length;
	uint32_t id;
	int type;
	int present;
	int imports_seen;
	int error;

	/* Walks top-level rules in order while @import rules remain active. */
	count = css_rule_model_count(model);
	imports_seen = 0;
	for (index = 0; index < count; index++) {
		id = css_rule_model_id(model, index);
		error = css_rule_model_source(model, id, &source, &length, &type, &present);
		if (error != 0)
			return error;

		/* Records each active @import rule with its exact source length and units. */
		if (type == 3) {
			imports_seen = 1;
			encoded_length = (uint64_t)length;
			header[0] = (uint16_t)type;
			header[1] = (uint16_t)((encoded_length >> 48) & 0xffffU);
			header[2] = (uint16_t)((encoded_length >> 32) & 0xffffU);
			header[3] = (uint16_t)((encoded_length >> 16) & 0xffffU);
			header[4] = (uint16_t)(encoded_length & 0xffffU);
			error = wb_units_append(out, header, 5U);
			if (error != 0)
				return error;
			error = wb_units_append(out, source, length);
			if (error != 0)
				return error;
			continue;
		}

		/* Allows @namespace rules before or among @import rules. */
		if (type == 10)
			continue;

		/* Allows leading @layer statements before the first @import; records any leading @layer block. */
		if (type == 100 && !imports_seen) {
			if (length != 0U && source[length - 1U] == ';')
				continue;
			encoded_length = (uint64_t)length;
			header[0] = (uint16_t)type;
			header[1] = (uint16_t)((encoded_length >> 48) & 0xffffU);
			header[2] = (uint16_t)((encoded_length >> 32) & 0xffffU);
			header[3] = (uint16_t)((encoded_length >> 16) & 0xffffU);
			header[4] = (uint16_t)(encoded_length & 0xffffU);
			error = wb_units_append(out, header, 5U);
			if (error != 0)
				return error;
			error = wb_units_append(out, source, length);
			if (error != 0)
				return error;
			continue;
		}

		/* Stops at the first rule after which no @import rule is active. */
		break;
	}

	/* Succeeded: out holds the active @import sequence signature. */
	return 0;
}

/* Reports whether sheet's active @import rules changed since its last recorded signature, updating it on change. */
static int
sheet_imports_changed(
	struct bind_style_sheet *sheet)
{
	struct wb_units current;
	int compared;
	int differs;
	int error;

	/* Computes the sheet's current active @import signature, failing closed on allocation failure. */
	wb_units_init(&current);
	error = sheet_import_signature(sheet->model, &current);
	if (error != 0) {
		wb_units_release(&current);
		return 1;
	}

	/* Compares the current active @import signature against the previously observed one. */
	differs = 0;
	if (current.length != sheet->import_signature.length) {
		differs = 1;
	} else if (current.length != 0U) {
		compared = memcmp(current.data, sheet->import_signature.data, current.length * sizeof(uint16_t));
		if (compared != 0)
			differs = 1;
	}

	/* Leaves the saved signature and remembered imports intact when nothing changed. */
	if (!differs) {
		wb_units_release(&current);
		return 0;
	}

	/* Replaces the saved signature so later non-import edits keep any newly judged imports. */
	wb_units_release(&sheet->import_signature);
	sheet->import_signature = current;

	/* Succeeded: reports that the sheet's active @import rules changed. */
	return 1;
}

/* Marks only genuine native owner edges; the CSS model owns no heap-cell references. */
static void
sheet_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct bind_style_sheet *sheet;
	struct bind_style_sheet *child;
	size_t index;

	/* The actual owner keeps its Document, binding realm and native identity graph reachable (an @import's sheet has none). */
	sheet = (struct bind_style_sheet *)cell;
	if (sheet->owner != NULL)
		vm_visit_fixed(visitor, &sheet->owner->node.cell);

	/* An @import's sheet keeps the sheet that holds its rule, and that one keeps the sheets of its rules. */
	if (sheet->parent != NULL)
		vm_visit_fixed(visitor, &sheet->parent->cell);
	for (index = 0; index < sheet->imports.count; index++) {
		child = *(struct bind_style_sheet **)wb_vector_at(&sheet->imports, index);
		vm_visit_fixed(visitor, &child->cell);
	}
	if (sheet->href != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, sheet->href);
	if (sheet->media_text != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, sheet->media_text);
	if (sheet->media_attribute != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, sheet->media_attribute);

	/* Public wrapper identity belongs to this actual source even after DOM retires it. */
	if (sheet->wrapper != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, sheet->wrapper);

	/* A lazily created rule collection retains its identity through the same native source. */
	if (sheet->rules != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, sheet->rules);

	/* Succeeded: every native owner edge of the retained source state was traced. */
	return;
}

#if VM_HEAP_NEW
/* Frees C source storage without reading possibly finalized DOM or Window cells. */
static void
sheet_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct bind_style_sheet *sheet;

	UNUSED_PARAMETER(heap);

	/* Finalizer order is irrelevant because only independently owned C buffers are destroyed. */
	sheet = (struct bind_style_sheet *)(void *)native;
	css_rule_model_destroy(sheet->model);
	wb_units_release(&sheet->original);
	wb_vector_release(&sheet->imports);
	free(sheet->location);

	/* Succeeded: no native source model or original Text buffer remains allocated. */
	return;
}
#else
/* Frees C source storage without reading possibly finalized DOM or Window cells. */
static void
sheet_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct bind_style_sheet *sheet;

	UNUSED_PARAMETER(heap);

	/* Finalizer order is irrelevant because only independently owned C buffers are destroyed. */
	sheet = (struct bind_style_sheet *)cell;
	css_rule_model_destroy(sheet->model);
	wb_units_release(&sheet->original);
	wb_units_release(&sheet->import_signature);
	wb_vector_release(&sheet->imports);
	free(sheet->location);

	/* Succeeded: no native source model or original Text buffer remains allocated. */
	return;
}
#endif

/* Gives the link's href against its document's base URL (the fragment kept), as an atom; NULL when it does not parse. */
static int
sheet_link_href(
	struct dom_element *element,
	struct vm_string **out)
{
	struct vm_string *href;
	struct net_url base;
	struct net_url parsed;
	struct wb_buffer text;
	struct wb_buffer serialized;
	int error;

	/* A link without an href has no URL. */
	*out = NULL;
	href = dom_attribute_ascii(element, "href");
	if (href == NULL)
		return 0;
	memset(&base, 0, sizeof(base));
	memset(&parsed, 0, sizeof(parsed));
	wb_buffer_init(&text);
	wb_buffer_init(&serialized);

	/* The href against the base, then written out. */
	error = bind_reflection_base(element->node.document, &base);
	if (error == 0)
		error = vm_string_to_utf8(href, &text);
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&text), text.length, &base, &parsed);
	if (error == 0)
		error = net_url_serialize(&parsed, 0, &serialized);
	if (error == 0) {
		*out = vm_string_from_utf8(element->node.document->heap, (const char *)serialized.data, serialized.length);
		if (*out == NULL)
			error = ENOMEM;
	}
	net_url_release(&parsed);
	net_url_release(&base);
	wb_buffer_release(&text);
	wb_buffer_release(&serialized);

	/* An href that does not parse is no URL, not a failure. */
	return error == ENOMEM ? error : 0;
}

/* Asks the host what a link's sheet is; a link that is not in a live page names none. */
static int
sheet_link_state(
	struct dom_element *element,
	struct bind_link_state *state)
{
	struct bind_window *window;

	memset(state, 0, sizeof(*state));
	state->status = BIND_LINK_NONE;
	if (element == NULL || element->ns != DOM_NS_HTML || element->tag != DOM_TAG_LINK)
		return 0;
	if (!dom_is_connected(&element->node))
		return 0;
	window = element->node.document->view;
	if (window == NULL || window->detached || window->host.link_sheet_state == NULL)
		return 0;
	return window->host.link_sheet_state(window->host.context, element, state);
}

/*
 * Obtains the current sheet of a <link>: the one made for the sheet the host has for its href, made again when the href
 * names another sheet.  While the host still waits for a sheet the one made before stays.
 */
static int
sheet_link_get(
	struct dom_element *element,
	struct bind_style_sheet **sheet)
{
	struct bind_link_state state;
	struct bind_style_sheet *current;
	struct bind_style_sheet *made;
	struct css_rule_model *model;
	struct wb_units signature;
	struct vm_heap *heap;
	struct vm_cell *root;
	struct vm_string *href;
	char *location;
	int error;

	/* What the host says. */
	*sheet = NULL;
	error = sheet_link_state(element, &state);
	if (error != 0)
		return error;
	current = (struct bind_style_sheet *)element->style_sheet;

	/* No sheet in use: none stays. */
	if (state.status == BIND_LINK_NONE) {
		element->style_sheet = NULL;
		return 0;
	}

	/* Not there yet: the earlier sheet, if any, is still the link's. */
	if (state.status == BIND_LINK_PENDING) {
		*sheet = current;
		return 0;
	}

	/* The sheet made for this location stays. */
	if (current != NULL && current->location != NULL && strcmp(current->location, state.location) == 0) {
		*sheet = current;
		return 0;
	}

	/* A new sheet: the element, which owns it, stays reachable while it is made. */
	heap = element->node.document->heap;
	root = &element->node.cell;
	error = vm_heap_add_root(heap, &root);
	if (error != 0)
		return error;

	/* The sheet's text (a failed one has none) parsed into a model. */
	error = sheet_model_of_state(heap, &state, &model, &location);
	if (error != 0) {
		vm_heap_remove_root(heap, &root);
		return error;
	}

	/* Snapshots the initial active @import rules so non-import CSSOM edits preserve remembered imports. */
	wb_units_init(&signature);
	error = sheet_import_signature(model, &signature);
	if (error != 0) {
		wb_units_release(&signature);
		css_rule_model_destroy(model);
		free(location);
		vm_heap_remove_root(heap, &root);
		return error;
	}

	/* Allocate traced storage only after all fallible native work succeeded. */
#if VM_HEAP_NEW
	made = (struct bind_style_sheet *)(void *)vm_native_new(heap, &sheet_class, sizeof(*made));
#else
	made = vm_heap_alloc(heap, &sheet_type, sizeof(*made));
#endif
	if (made == NULL) {
		wb_units_release(&signature);
		css_rule_model_destroy(model);
		free(location);
		vm_heap_remove_root(heap, &root);
		return ENOMEM;
	}
#if !VM_HEAP_NEW
	memset((char *)made + sizeof(made->cell), 0, sizeof(*made) - sizeof(made->cell));
#endif
	made->owner = element;
	made->model = model;
	wb_units_init(&made->original);
	made->import_signature = signature;
	made->imports_changed = 0;
	wb_vector_init(&made->imports, sizeof(struct bind_style_sheet *));
	made->link = 1;
	made->clean = state.clean;
	made->location = location;

	/* The element holds the sheet before the href's atom is made, which may collect. */
	element->style_sheet = &made->cell;
	dom_node_barrier(&element->node, made);
	error = sheet_link_href(element, &href);
	if (error == 0) {
		made->href = href;
		vm_heap_barrier(heap, &made->cell, href);
	}
	vm_heap_remove_root(heap, &root);
	if (error != 0)
		return error;
	*sheet = made;
	return 0;
}

/* Parses the host's sheet (a failed one has no text) into a rule model and copies its location; on failure both are NULL. */
static int
sheet_model_of_state(
	struct vm_heap *heap,
	const struct bind_link_state *state,
	struct css_rule_model **model,
	char **location)
{
	struct wb_units units;
	int error;

	/* The text, then its rules. */
	*model = NULL;
	*location = NULL;
	error = 0;
	wb_units_init(&units);
	if (state->status == BIND_LINK_LOADED)
		error = wb_utf8_to_units(state->bytes, state->length, &units);
	if (error == 0)
		error = css_rule_model_create(model, heap, units.data, units.length);
	wb_units_release(&units);

	/* The key of the sheet in the host's table. */
	if (error == 0) {
		*location = strdup(state->location);
		if (*location == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		css_rule_model_destroy(*model);
		*model = NULL;
		return error;
	}

	/* Succeeded: the caller owns both. */
	return 0;
}

/* Finds the sheet made for a rule of a sheet, or NULL. */
static struct bind_style_sheet *
sheet_import_find(
	const struct bind_style_sheet *parent,
	uint32_t rule)
{
	struct bind_style_sheet *child;
	size_t index;

	/* One sheet at most for each rule. */
	for (index = 0; index < parent->imports.count; index++) {
		child = *(struct bind_style_sheet **)wb_vector_at(&parent->imports, index);
		if (child->parent_rule == rule)
			return child;
	}

	/* None made yet. */
	return NULL;
}

/* Asks the host what the URL of an @import rule names and makes the sheet of what came; parent is rooted by the caller. */
static int
sheet_import_ask(
	struct dom_document *document,
	struct bind_style_sheet *parent,
	uint32_t rule,
	const char *url,
	struct bind_style_sheet **sheet)
{
	const struct bind_style_sheet *top;
	struct dom_element *element;
	struct bind_window *window;
	struct bind_link_state state;
	struct wb_buffer href;
	int error;

	/* The element whose sheets these are, which must still be of this document, in a live window. */
	top = parent;
	while (top->parent != NULL)
		top = top->parent;
	element = top->owner;
	window = document->view;
	if (window == NULL || window->detached || window->host.import_sheet_state == NULL)
		return 0;
	if (element == NULL || element->node.document != document)
		return 0;

	/* What the host says; nothing to show until the sheet is there. */
	memset(&state, 0, sizeof(state));
	state.status = BIND_LINK_NONE;
	wb_buffer_init(&href);
	error = window->host.import_sheet_state(window->host.context, element, parent->location, url, &state, &href);
	if (error == 0 && (state.status == BIND_LINK_LOADED || state.status == BIND_LINK_FAILED))
		error = sheet_import_build(document, parent, rule, &state, &href, sheet);
	wb_buffer_release(&href);
	if (error != 0)
		return error;

	/* Succeeded: *sheet is the new sheet, or NULL. */
	return 0;
}

/* Makes the sheet of an @import rule from the host's sheet and keeps it in the sheet that holds the rule (which is rooted). */
static int
sheet_import_build(
	struct dom_document *document,
	struct bind_style_sheet *parent,
	uint32_t rule,
	const struct bind_link_state *state,
	const struct wb_buffer *href,
	struct bind_style_sheet **sheet)
{
	const struct bind_style_sheet *above;
	struct bind_style_sheet *made;
	struct css_rule_model *model;
	struct wb_units signature;
	struct vm_heap *heap;
	struct vm_string *string;
	char *location;
	int error;

	/* A sheet that imports itself, straight or through others, has no sheet for that rule. */
	for (above = parent; above != NULL; above = above->parent) {
		if (above->location != NULL && strcmp(above->location, state->location) == 0)
			return 0;
	}

	/* The rules of the sheet (a failed one has none). */
	heap = document->heap;
	error = sheet_model_of_state(heap, state, &model, &location);
	if (error != 0)
		return error;

	/* Snapshots the initial active @import rules so non-import CSSOM edits preserve remembered imports. */
	wb_units_init(&signature);
	error = sheet_import_signature(model, &signature);
	if (error != 0) {
		wb_units_release(&signature);
		css_rule_model_destroy(model);
		free(location);
		return error;
	}

	/* Traced storage only after the fallible native work; nothing is allocated in the heap before the parent holds it. */
#if VM_HEAP_NEW
	made = (struct bind_style_sheet *)(void *)vm_native_new(heap, &sheet_class, sizeof(*made));
#else
	made = vm_heap_alloc(heap, &sheet_type, sizeof(*made));
#endif
	if (made == NULL) {
		wb_units_release(&signature);
		css_rule_model_destroy(model);
		free(location);
		return ENOMEM;
	}
#if !VM_HEAP_NEW
	memset((char *)made + sizeof(made->cell), 0, sizeof(*made) - sizeof(made->cell));
#endif
	made->parent = parent;
	made->parent_rule = rule;
	wb_vector_init(&made->imports, sizeof(struct bind_style_sheet *));
	wb_units_init(&made->original);
	made->import_signature = signature;
	made->imports_changed = 0;
	made->model = model;
	made->location = location;

	/* Whether the document may read the rules is the host's answer alone. */
	made->clean = state->clean;

	/* The parent keeps it (a failed push leaves it to the collector, which frees its model and location). */
	error = wb_vector_push(&parent->imports, &made);
	if (error != 0)
		return ENOMEM;
	vm_heap_barrier(heap, &parent->cell, made);

	/* The href's string, made after the sheet is reachable, as it may collect. */
	string = vm_string_from_utf8(heap, wb_buffer_string(href), href->length);
	if (string == NULL)
		return ENOMEM;
	made->href = string;
	vm_heap_barrier(heap, &made->cell, string);

	/* Succeeded: the rule's sheet. */
	*sheet = made;
	return 0;
}

/* Tells whether a <style> element's type names CSS: no type, an empty one, or text/css in any case. */
int
bind_style_type_css(
	const struct dom_element *element)
{
	static const char css_type[] = "text/css";
	struct vm_string *type;
	uint16_t unit;
	size_t index;

	type = dom_attribute_ascii(element, "type");
	if (type == NULL || type->length == 0)
		return 1;
	if (type->length != sizeof(css_type) - 1)
		return 0;
	for (index = 0; index < sizeof(css_type) - 1; index++) {
		unit = vm_string_at(type, index);
		if (unit >= 'A' && unit <= 'Z')
			unit += 'a' - 'A';
		if (unit != (unsigned char)css_type[index])
			return 0;
	}
	return 1;
}

/* Obtains the sheet of a <style> or <link> element. */
int
bind_element_sheet_get(
	struct dom_element *element,
	struct bind_style_sheet **sheet)
{
	if (element != NULL && element->ns == DOM_NS_HTML && element->tag == DOM_TAG_LINK)
		return sheet_link_get(element, sheet);
	return bind_style_sheet_get(element, sheet);
}

/* Tells whether a <link> has a sheet now, without making one. */
int
bind_link_sheet_present(
	struct dom_element *element)
{
	struct bind_link_state state;

	if (sheet_link_state(element, &state) != 0)
		return 0;
	if (state.status == BIND_LINK_LOADED || state.status == BIND_LINK_FAILED)
		return 1;
	if (state.status == BIND_LINK_PENDING && element->style_sheet != NULL)
		return 1;
	return 0;
}

/* Tells how the cascade uses the sheet a link has for location; the sheet is not made here. */
int
bind_link_sheet_use(
	struct dom_element *element,
	const char *location,
	struct wb_units *units,
	enum bind_sheet_use *use,
	struct bind_style_sheet **found)
{
	struct bind_style_sheet *sheet;

	/* A link without a CSSOM sheet of that location is used as fetched. */
	*use = BIND_SHEET_ORIGINAL;
	*found = NULL;
	sheet = (struct bind_style_sheet *)element->style_sheet;
	if (sheet == NULL || !sheet->link || sheet->location == NULL || strcmp(sheet->location, location) != 0)
		return 0;
	*found = sheet;
	if (sheet->disabled) {
		*use = BIND_SHEET_DISABLED;
		return 0;
	}
	if (!sheet->changed)
		return 0;
	*use = BIND_SHEET_EDITED;
	return css_rule_model_text(sheet->model, units);
}

/*
 * Tells how the cascade uses the sheet of one @import rule of parent's sheet: the rule that begins at start in the text the
 * sheet is parsed from and whose import is at location.  A rule with no sheet made yet, or one made for another location, is
 * used as fetched.
 */
int
bind_import_sheet_use(
	struct bind_style_sheet *parent,
	size_t start,
	const char *location,
	struct wb_units *units,
	enum bind_sheet_use *use,
	struct bind_style_sheet **found)
{
	struct bind_style_sheet *sheet;
	uint32_t rule;
	int error;

	/* A sheet with no sheets of its own rules has nothing to say. */
	*use = BIND_SHEET_ORIGINAL;
	*found = NULL;
	if (parent == NULL || parent->imports.count == 0)
		return 0;

	/* The rule the cascade is at, and its sheet. */
	rule = css_rule_model_import_at(parent->model, parent->changed, start);
	if (rule == 0)
		return 0;
	sheet = sheet_import_find(parent, rule);
	if (sheet == NULL || sheet->location == NULL || strcmp(sheet->location, location) != 0)
		return 0;
	*found = sheet;
	if (sheet->disabled) {
		*use = BIND_SHEET_DISABLED;
		return 0;
	}
	if (!sheet->changed)
		return 0;

	/* The text the CSSOM left. */
	*use = BIND_SHEET_EDITED;
	error = css_rule_model_text(sheet->model, units);
	if (error != 0)
		return error;

	/* Succeeded: units has the edited text. */
	return 0;
}

/*
 * Obtains the sheet of one @import rule of parent's model (rule is its identity there): the same object each time, made when
 * first asked from what the host has for the URL the rule names.
 */
int
bind_import_sheet_get(
	struct dom_document *document,
	struct bind_style_sheet *parent,
	uint32_t rule,
	struct bind_style_sheet **sheet)
{
	struct bind_style_sheet *child;
	struct vm_heap *heap;
	struct vm_cell *root;
	const uint16_t *source;
	struct wb_buffer url;
	size_t length;
	int type;
	int present;
	int named;
	int error;

	/* A sheet made for the rule before is the rule's. */
	*sheet = NULL;
	child = sheet_import_find(parent, rule);
	if (child != NULL) {
		*sheet = child;
		return 0;
	}

	/* Only an @import rule has one; a deleted rule keeps its source, so its sheet can still be made. */
	error = css_rule_model_source(parent->model, rule, &source, &length, &type, &present);
	if (error != 0 || type != 3)
		return 0;

	/* The sheet that holds the rule stays reachable while the URL is read and the sheet made. */
	heap = document->heap;
	root = &parent->cell;
	error = vm_heap_add_root(heap, &root);
	if (error != 0)
		return error;

	/* The URL as the sheet parser reads it, then what the host has for it. */
	wb_buffer_init(&url);
	named = 0;
	error = css_rule_import_url(heap, source, length, &url, &named);
	if (error == 0 && named)
		error = sheet_import_ask(document, parent, rule, wb_buffer_string(&url), sheet);
	wb_buffer_release(&url);
	vm_heap_remove_root(heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: *sheet is the rule's sheet, or NULL. */
	return 0;
}

/* The media text that applies to a sheet now: what the CSSOM set, until the media attribute changes. */
struct vm_string *
bind_style_sheet_media_now(
	struct bind_style_sheet *sheet)
{
	struct vm_string *attribute;

	/* The sheet of an @import has no element, and no media of its own (the rule's media is its rule's). */
	if (sheet->owner == NULL)
		return NULL;
	attribute = dom_attribute_ascii(sheet->owner, "media");
	if (sheet->media_text != NULL && attribute == sheet->media_attribute)
		return sheet->media_text;
	return attribute;
}

/* Appends the media text of a <style> or <link> that applies now; *present says there is one. */
int
bind_style_sheet_media(
	struct dom_element *element,
	struct wb_units *units,
	int *present)
{
	struct bind_style_sheet *sheet;
	struct vm_string *media;
	size_t index;
	int error;

	/* The sheet's own text when it has one, the attribute otherwise. */
	*present = 0;
	sheet = (struct bind_style_sheet *)element->style_sheet;
	media = sheet != NULL ? bind_style_sheet_media_now(sheet) : dom_attribute_ascii(element, "media");
	if (media == NULL)
		return 0;
	*present = 1;
	error = 0;
	for (index = 0; index < media->length && error == 0; index++)
		error = wb_units_append_code_point(units, vm_string_at(media, index));
	return error;
}
