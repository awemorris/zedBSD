/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Owns traced inline CSS sources independently of primary or managed-child C engines.
 */

#include "bind/internal.h"
#include "css/css.h"
#include "net/net.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>


static int sheet_original(struct dom_element *element, struct wb_units *units);
static void sheet_trace(struct vm_heap *heap, struct vm_cell *cell);
static void sheet_finalize(struct vm_heap *heap, struct vm_cell *cell);
static int sheet_link_state(struct dom_element *element, struct bind_link_state *state);
static int sheet_link_href(struct dom_element *element, struct vm_string **out);
static int sheet_link_get(struct dom_element *element, struct bind_style_sheet **sheet);

/* This descriptor owns traced state storage without registering a permanent root; <style> and <link> sheets share it. */
static const struct vm_cell_type sheet_type = { "inline-style-source", sheet_trace, sheet_finalize, VM_CELL_FIXED };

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

	/* Allocate traced source storage only after all fallible parser work succeeded. */
	made = vm_heap_alloc(heap, &sheet_type, sizeof(*made));
	if (made == NULL) {
		css_rule_model_destroy(model);
		wb_units_release(&units);
		vm_heap_remove_root(heap, &root);
		return ENOMEM;
	}

	/* Complete native ownership before publishing the current association. */
	made->owner = element;
	made->model = model;
	made->original = units;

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
	struct dom_element *owner;
	struct dom_node *top;
	int connected;

	/* A saved old model can change independently without changing the owner's current association. */
	owner = sheet->owner;
	if (owner->style_sheet != &sheet->cell)
		return;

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

/* Marks only genuine native owner edges; the CSS model owns no heap-cell references. */
static void
sheet_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct bind_style_sheet *sheet;

	/* The actual owner keeps its Document, binding realm and native identity graph reachable. */
	sheet = (struct bind_style_sheet *)cell;
	vm_heap_mark(heap, &sheet->owner->node.cell);
	if (sheet->href != NULL)
		vm_heap_mark(heap, &sheet->href->cell);
	if (sheet->media_text != NULL)
		vm_heap_mark(heap, &sheet->media_text->cell);
	if (sheet->media_attribute != NULL)
		vm_heap_mark(heap, &sheet->media_attribute->cell);

	/* Public wrapper identity belongs to this actual source even after DOM retires it. */
	if (sheet->wrapper != NULL)
		VM_HEAP_TRACE_FIELD(heap, sheet->wrapper);

	/* A lazily created rule collection retains its identity through the same native source. */
	if (sheet->rules != NULL)
		VM_HEAP_TRACE_FIELD(heap, sheet->rules);

	/* Succeeded: every native owner edge of the retained source state was traced. */
	return;
}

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
	free(sheet->location);

	/* Succeeded: no native source model or original Text buffer remains allocated. */
	return;
}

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
	struct wb_units units;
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
	wb_units_init(&units);
	if (state.status == BIND_LINK_LOADED)
		error = wb_utf8_to_units(state.bytes, state.length, &units);
	model = NULL;
	if (error == 0)
		error = css_rule_model_create(&model, heap, units.data, units.length);
	wb_units_release(&units);
	location = NULL;
	if (error == 0) {
		location = strdup(state.location);
		if (location == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		css_rule_model_destroy(model);
		vm_heap_remove_root(heap, &root);
		return error;
	}

	/* Allocate traced storage only after all fallible native work succeeded. */
	made = vm_heap_alloc(heap, &sheet_type, sizeof(*made));
	if (made == NULL) {
		css_rule_model_destroy(model);
		free(location);
		vm_heap_remove_root(heap, &root);
		return ENOMEM;
	}
	memset((char *)made + sizeof(made->cell), 0, sizeof(*made) - sizeof(made->cell));
	made->owner = element;
	made->model = model;
	wb_units_init(&made->original);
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
	enum bind_sheet_use *use)
{
	struct bind_style_sheet *sheet;

	/* A link without a CSSOM sheet of that location is used as fetched. */
	*use = BIND_SHEET_ORIGINAL;
	sheet = (struct bind_style_sheet *)element->style_sheet;
	if (sheet == NULL || !sheet->link || sheet->location == NULL || strcmp(sheet->location, location) != 0)
		return 0;
	if (sheet->disabled) {
		*use = BIND_SHEET_DISABLED;
		return 0;
	}
	if (!sheet->changed)
		return 0;
	*use = BIND_SHEET_EDITED;
	return css_rule_model_text(sheet->model, units);
}

/* The media text that applies to a sheet now: what the CSSOM set, until the media attribute changes. */
struct vm_string *
bind_style_sheet_media_now(
	struct bind_style_sheet *sheet)
{
	struct vm_string *attribute;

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
