/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A page's links: the Link annotations of a page, where each is on the page
 * as it is shown and where it goes (a URI, or a page and a place on it,
 * through a named destination when the link names one).  A file is not
 * trusted: a broken annotation is left out on its own, and the work of one
 * page is bounded.
 */

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <pdf.h>

#include "internal.h"

/* The most links of a page, the longest URI, the deepest name tree, and the most steps one page's links take. */
#define LINKS_MAX		2048U
#define LINKS_URI_MAX		4096U
#define LINKS_URI_RAW_MAX	(64U * 1024U)
#define LINKS_QUADS_MAX		64U
#define LINKS_DEPTH_MAX		32
#define LINKS_STEPS_MAX		20000000UL

/* The bits of an annotation's flags that keep it from being shown. */
#define LINKS_FLAG_HIDDEN	2L
#define LINKS_FLAG_NO_VIEW	32L

/* The links of one page while they are read, and the steps the page has taken. */
struct links_state {
	struct pdf_document *document;
	struct pdf_page_links *links;
	size_t capacity;
	double matrix[6];
	double width;
	double height;
	unsigned long steps;
};

/* A rectangle of the page as shown. */
struct links_area {
	double left;
	double top;
	double right;
	double bottom;
};

/* Where one annotation goes: a URI the annotation's links copy, or a page. */
struct links_target {
	unsigned kind;
	char *uri;
	size_t page;
	double page_top;
};

static int links_annotation(struct links_state *state, struct pdf_object *value);
static int links_action(struct links_state *state, struct pdf_object *annotation, struct links_target *target);
static int links_uri(struct links_state *state, struct pdf_object *action, struct links_target *target);
static int links_destination(struct links_state *state, struct pdf_object *value, size_t *page, double *top);
static int links_destination_page(struct links_state *state, struct pdf_object *first, size_t *page);
static int links_destination_top(struct links_state *state, struct pdf_object *array, size_t page, double *top);
static int links_named(struct links_state *state, const struct pdf_object *name, struct pdf_object **found);
static int links_tree(struct links_state *state, struct pdf_object *node, const struct pdf_object *name, int depth, struct pdf_object **found);
static int links_compare(const struct pdf_object *first, const struct pdf_object *second);
static int links_place(struct links_state *state, struct pdf_object *annotation, const struct links_target *target);
static int links_numbers(struct links_state *state, const struct pdf_object *array, size_t first, size_t count, double *numbers);
static void links_bound(const struct links_state *state, const double *points, size_t count, struct links_area *area);
static int links_add(struct links_state *state, const struct links_area *area, const struct links_target *target);

/*
 * Lists the links of a page.
 *
 * index counts the pages from 0.  A broken annotation is left out on its
 * own; the call fails only for a page the document does not have (EINVAL)
 * and for memory (ENOMEM).  A page whose box, dictionary or annotation list
 * cannot be read has no links.
 */
int
pdf_page_links_open(
	struct pdf_document *document,
	size_t index,
	struct pdf_page_links **links)
{
	struct links_state state;
	struct pdf_page_box box;
	struct pdf_object *page;
	struct pdf_object *resources;
	struct pdf_object *annotations;
	size_t at;
	int error;

	/* Refuses a missing document or place for the answer, and a page that is not there. */
	if (links == NULL)
		return EINVAL;
	*links = NULL;
	if (document == NULL || index >= pdf_document_page_count(document))
		return EINVAL;

	/* Starts an empty list. */
	memset(&state, 0, sizeof(state));
	state.document = document;
	state.links = calloc(1, sizeof(*state.links));
	if (state.links == NULL)
		return ENOMEM;

	/* Finds how the page is shown; a page without a usable box has no links. */
	error = pdf_document_page_box(document, index, &box);
	if (error == 0) {
		pdf_page_base_matrix(&box, state.matrix);
		state.width = box.width;
		state.height = box.height;
		error = pdf_reader_page(document, index, &page, &resources);
	}

	/* Finds the page's annotations. */
	annotations = NULL;
	if (error == 0)
		error = pdf_reader_resolve_key(document, page, "Annots", &annotations);
	if (error == ENOMEM) {
		pdf_page_links_close(state.links);
		return ENOMEM;
	}

	/* A page whose annotations cannot be read has none. */
	if (error != 0 || annotations->type != PDF_OBJECT_ARRAY) {
		*links = state.links;
		return 0;
	}

	/* Reads each annotation; only memory running out ends the page. */
	for (at = 0; at < annotations->count && state.links->count < LINKS_MAX; at++) {
		error = links_annotation(&state, annotations->values[at]);
		if (error == ENOMEM) {
			pdf_page_links_close(state.links);
			return ENOMEM;
		}
	}

	/* Succeeded: links lists what the page links to. */
	*links = state.links;
	return 0;
}

/*
 * Frees a page's links.
 *
 * links may be NULL.
 */
void
pdf_page_links_close(
	struct pdf_page_links *links)
{
	size_t at;

	/* Nothing to free. */
	if (links == NULL)
		return;

	/* Frees each link's own URI, then the list. */
	for (at = 0; at < links->count; at++)
		free((char *)links->links[at].uri);
	free(links->links);
	free(links);
}

/*
 * Reads a destination, looking its name up once, as a page and how far down
 * the page, -1 when it does not say.
 *
 * *steps is the work done for the answer so far, which the search adds to and
 * is bounded by.  A destination that goes to no page of the document is
 * ENOENT; memory running out is ENOMEM.
 */
int
pdf_links_destination(
	struct pdf_document *document,
	struct pdf_object *value,
	unsigned long *steps,
	size_t *page,
	double *top)
{
	struct links_state state;
	int error;

	/* Reads it as a link's destination is read, counting on. */
	memset(&state, 0, sizeof(state));
	state.document = document;
	state.steps = *steps;
	error = links_destination(&state, value, page, top);
	*steps = state.steps;
	if (error != 0)
		return error;

	/* Succeeded: page and top are the destination. */
	return 0;
}

/* Reads one annotation, adding its links when it is a shown link that goes somewhere. */
static int
links_annotation(
	struct links_state *state,
	struct pdf_object *value)
{
	struct pdf_object *annotation;
	struct pdf_object *subtype;
	struct pdf_object *flags;
	struct links_target target;
	int is_link;
	int error;

	/* Only a dictionary is an annotation. */
	error = pdf_reader_resolve(state->document, value, &annotation);
	if (error != 0)
		return error;
	if (annotation->type != PDF_OBJECT_DICTIONARY)
		return ENOENT;

	/* Only a link annotation is read. */
	error = pdf_reader_resolve_key(state->document, annotation, "Subtype", &subtype);
	if (error != 0)
		return error;
	is_link = pdf_object_is_name(subtype, "Link");
	if (!is_link)
		return ENOENT;

	/* A hidden annotation, or one not for viewing, is not listed. */
	error = pdf_reader_resolve_key(state->document, annotation, "F", &flags);
	if (error != 0)
		return error;
	if (flags->type == PDF_OBJECT_INTEGER && (flags->integer & (LINKS_FLAG_HIDDEN | LINKS_FLAG_NO_VIEW)) != 0)
		return ENOENT;

	/* Finds where the link goes. */
	memset(&target, 0, sizeof(target));
	error = links_action(state, annotation, &target);
	if (error != 0)
		return error;

	/* Adds the link over each of its areas. */
	error = links_place(state, annotation, &target);
	free(target.uri);
	if (error != 0)
		return error;

	/* Succeeded: the annotation's links are listed. */
	return 0;
}

/* Reads where an annotation goes: its action, or its destination when it has no action. */
static int
links_action(
	struct links_state *state,
	struct pdf_object *annotation,
	struct links_target *target)
{
	struct pdf_object *action;
	struct pdf_object *type;
	int matches;
	int error;

	/* Finds the action, which takes the place of a destination. */
	error = pdf_reader_resolve_key(state->document, annotation, "A", &action);
	if (error != 0)
		return error;
	if (action->type == PDF_OBJECT_NULL) {
		target->kind = PDF_LINK_PAGE;
		error = links_destination(state, pdf_object_get(annotation, "Dest"), &target->page, &target->page_top);
		return error;
	}

	if (action->type != PDF_OBJECT_DICTIONARY)
		return ENOENT;

	/* A URI action and a go-to action are read; any other goes nowhere. */
	error = pdf_reader_resolve_key(state->document, action, "S", &type);
	if (error != 0)
		return error;
	matches = pdf_object_is_name(type, "URI");
	if (matches) {
		error = links_uri(state, action, target);
		return error;
	}

	matches = pdf_object_is_name(type, "GoTo");
	if (!matches)
		return ENOENT;

	/* Reads the place the go-to action names. */
	target->kind = PDF_LINK_PAGE;
	error = links_destination(state, pdf_object_get(action, "D"), &target->page, &target->page_top);
	if (error != 0)
		return error;

	/* Succeeded: target is a page. */
	return 0;
}

/* Reads a URI action's URI as printable ASCII, the bytes that are not percent-encoded. */
static int
links_uri(
	struct links_state *state,
	struct pdf_object *action,
	struct links_target *target)
{
	static const char digits[] = "0123456789ABCDEF";
	struct pdf_object *uri;
	const unsigned char *bytes;
	size_t length;
	size_t made;
	size_t at;
	size_t out;
	char *text;
	int error;

	/* The URI is a string; a very long one is not read. */
	error = pdf_reader_resolve_key(state->document, action, "URI", &uri);
	if (error != 0)
		return error;
	if (uri->type != PDF_OBJECT_STRING || uri->length > LINKS_URI_RAW_MAX)
		return ENOENT;

	/* Takes off the white space and controls at both ends. */
	bytes = uri->bytes;
	length = uri->length;
	while (length > 0 && bytes[0] <= 0x20U) {
		bytes++;
		length--;
	}

	while (length > 0 && bytes[length - 1] <= 0x20U)
		length--;

	/* Measures the text; a control inside is refused. */
	made = 0;
	for (at = 0; at < length; at++) {
		/* A control character is not part of a URI. */
		if (bytes[at] < 0x20U || bytes[at] == 0x7fU)
			return ENOENT;

		/* A space and a byte past ASCII take three characters. */
		made++;
		if (bytes[at] == 0x20U || bytes[at] >= 0x80U)
			made += 2;
	}

	if (made == 0 || made > LINKS_URI_MAX)
		return ENOENT;

	/* Writes the text. */
	text = malloc(made + 1);
	if (text == NULL)
		return ENOMEM;
	out = 0;
	for (at = 0; at < length; at++) {
		/* Printable ASCII other than the space stands as it is. */
		if (bytes[at] != 0x20U && bytes[at] < 0x80U) {
			text[out] = (char)bytes[at];
			out++;
			continue;
		}

		text[out] = '%';
		text[out + 1] = digits[bytes[at] >> 4];
		text[out + 2] = digits[bytes[at] & 0x0fU];
		out += 3;
	}

	/* Succeeded: target is the URI, which the caller frees. */
	text[out] = '\0';
	target->kind = PDF_LINK_URI;
	target->uri = text;
	return 0;
}

/* Reads a destination, looking its name up once, as a page and how far down the page. */
static int
links_destination(
	struct links_state *state,
	struct pdf_object *value,
	size_t *page,
	double *top)
{
	struct pdf_object *destination;
	struct pdf_object *named;
	int error;

	/* Finds the destination the link gives. */
	error = pdf_reader_resolve(state->document, value, &destination);
	if (error != 0)
		return error;

	/* A name or a string stands for a destination of the document. */
	if (destination->type == PDF_OBJECT_NAME || destination->type == PDF_OBJECT_STRING) {
		error = links_named(state, destination, &named);
		if (error != 0)
			return error;
		error = pdf_reader_resolve(state->document, named, &destination);
		if (error != 0)
			return error;
	}

	/* A dictionary holds the destination as its /D. */
	if (destination->type == PDF_OBJECT_DICTIONARY) {
		error = pdf_reader_resolve_key(state->document, destination, "D", &destination);
		if (error != 0)
			return error;
	}

	/* A destination is an array that starts with its page. */
	if (destination->type != PDF_OBJECT_ARRAY || destination->count < 1)
		return ENOENT;

	/* Finds the page, then the place on it. */
	error = links_destination_page(state, destination->values[0], page);
	if (error != 0)
		return error;
	error = links_destination_top(state, destination, *page, top);
	if (error != 0)
		return error;

	/* Succeeded: page and top are the destination. */
	return 0;
}

/* Finds the page a destination's first element names, a reference or a page's number. */
static int
links_destination_page(
	struct links_state *state,
	struct pdf_object *first,
	size_t *page)
{
	struct pdf_object *reference;
	size_t count;
	size_t index;
	int error;

	/* A number counts the pages from 0. */
	count = pdf_document_page_count(state->document);
	if (first->type == PDF_OBJECT_INTEGER) {
		if (first->integer < 0 || (unsigned long)first->integer >= count)
			return ENOENT;
		*page = (size_t)first->integer;
		return 0;
	}

	/* A reference is compared with each page's own, as it is written. */
	if (first->type != PDF_OBJECT_REFERENCE)
		return ENOENT;
	for (index = 0; index < count; index++) {
		/* Stops once the page has looked through too much. */
		if (state->steps > LINKS_STEPS_MAX)
			return ENOENT;
		state->steps++;

		/* Takes the page with the same object; a page written inside its parent has none. */
		error = pdf_reader_page_reference(state->document, index, &reference);
		if (error != 0)
			continue;
		if (reference->number == first->number && reference->generation == first->generation) {
			*page = index;
			return 0;
		}
	}

	/* The document has no such page. */
	return ENOENT;
}

/* Reads how far down the shown page a destination's place is, -1 when it does not say. */
static int
links_destination_top(
	struct links_state *state,
	struct pdf_object *array,
	size_t page,
	double *top)
{
	struct pdf_page_box box;
	struct pdf_object *fit;
	double matrix[6];
	double number;
	double down;
	size_t at;
	int matches;
	int error;

	/* Nothing is said until a number is read. */
	*top = -1.0;
	if (array->count < 2)
		return 0;

	/* The way of fitting tells which element is the top. */
	error = pdf_reader_resolve(state->document, array->values[1], &fit);
	if (error != 0)
		return error;
	at = 0;
	matches = pdf_object_is_name(fit, "XYZ");
	if (matches)
		at = 3;
	matches = pdf_object_is_name(fit, "FitH");
	if (matches)
		at = 2;
	matches = pdf_object_is_name(fit, "FitBH");
	if (matches)
		at = 2;
	matches = pdf_object_is_name(fit, "FitR");
	if (matches)
		at = 5;
	if (at == 0 || at >= array->count)
		return 0;

	/* A top that is not a finite number says nothing. */
	error = links_numbers(state, array, at, 1, &number);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;

	/* Moves the point into the destination page's shown space; a quarter turn leaves no height to say. */
	error = pdf_document_page_box(state->document, page, &box);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0 || box.rotation == 90 || box.rotation == 270)
		return 0;
	pdf_page_base_matrix(&box, matrix);
	down = matrix[1] * box.crop_left + matrix[3] * number + matrix[5];

	/* Keeps the place within the page. */
	if (down < 0.0)
		down = 0.0;
	if (down > box.height)
		down = box.height;

	/* Succeeded: top is how far down the page the place is. */
	*top = down;
	return 0;
}

/* Looks a destination's name up in the catalog's /Dests, then in its name tree. */
static int
links_named(
	struct links_state *state,
	const struct pdf_object *name,
	struct pdf_object **found)
{
	struct pdf_object *trailer;
	struct pdf_object *catalog;
	struct pdf_object *table;
	struct pdf_object *names;
	size_t index;
	int difference;
	int error;

	/* The catalog holds both places a name can be in. */
	pdf_reader_roots(state->document, &trailer, &catalog);

	/* The older table: a dictionary whose keys are names. */
	error = pdf_reader_resolve_key(state->document, catalog, "Dests", &table);
	if (error != 0)
		return error;
	if (table->type == PDF_OBJECT_DICTIONARY) {
		for (index = 0; index < table->count; index++) {
			/* Stops once the page has looked through too much. */
			if (state->steps > LINKS_STEPS_MAX)
				return ENOENT;
			state->steps++;

			difference = links_compare(table->keys[index], name);
			if (difference == 0) {
				*found = table->values[index];
				return 0;
			}
		}
	}

	/* The newer tree of names. */
	error = pdf_reader_resolve_key(state->document, catalog, "Names", &names);
	if (error != 0)
		return error;
	error = links_tree(state, pdf_object_get(names, "Dests"), name, 0, found);
	if (error != 0)
		return error;

	/* Succeeded: found is what the name stands for. */
	return 0;
}

/* Looks a name up in a name tree, skipping the nodes whose limits leave it out. */
static int
links_tree(
	struct links_state *state,
	struct pdf_object *node,
	const struct pdf_object *name,
	int depth,
	struct pdf_object **found)
{
	struct pdf_object *tree;
	struct pdf_object *limits;
	struct pdf_object *low;
	struct pdf_object *high;
	struct pdf_object *pairs;
	struct pdf_object *kids;
	struct pdf_object *key;
	size_t index;
	int below;
	int above;
	int difference;
	int error;

	/* Refuses a tree too deep, and a search that has gone on too long. */
	if (depth > LINKS_DEPTH_MAX || state->steps > LINKS_STEPS_MAX)
		return ENOENT;
	state->steps++;

	/* Finds the node; one that is not a dictionary holds nothing. */
	error = pdf_reader_resolve(state->document, node, &tree);
	if (error != 0)
		return error;
	if (tree->type != PDF_OBJECT_DICTIONARY)
		return ENOENT;

	/* A node whose limits are two strings around other names is not walked. */
	error = pdf_reader_resolve_key(state->document, tree, "Limits", &limits);
	if (error != 0)
		return error;
	if (limits->type == PDF_OBJECT_ARRAY && limits->count == 2) {
		error = pdf_reader_resolve(state->document, limits->values[0], &low);
		if (error != 0)
			return error;
		error = pdf_reader_resolve(state->document, limits->values[1], &high);
		if (error != 0)
			return error;
		if (low->type == PDF_OBJECT_STRING && high->type == PDF_OBJECT_STRING) {
			below = links_compare(name, low);
			above = links_compare(name, high);
			if (below < 0 || above > 0)
				return ENOENT;
		}
	}

	/* Looks through the node's own pairs of name and destination. */
	error = pdf_reader_resolve_key(state->document, tree, "Names", &pairs);
	if (error != 0)
		return error;
	if (pairs->type == PDF_OBJECT_ARRAY) {
		for (index = 0; index + 1 < pairs->count; index += 2) {
			/* Stops once the page has looked through too much. */
			if (state->steps > LINKS_STEPS_MAX)
				return ENOENT;
			state->steps++;

			/* A name that cannot be read is passed over. */
			error = pdf_reader_resolve(state->document, pairs->values[index], &key);
			if (error == ENOMEM)
				return ENOMEM;
			if (error != 0 || (key->type != PDF_OBJECT_STRING && key->type != PDF_OBJECT_NAME))
				continue;
			difference = links_compare(key, name);
			if (difference == 0) {
				*found = pairs->values[index + 1];
				return 0;
			}
		}
	}

	/* Looks through the node's kids; a broken one is passed over. */
	error = pdf_reader_resolve_key(state->document, tree, "Kids", &kids);
	if (error != 0)
		return error;
	if (kids->type == PDF_OBJECT_ARRAY) {
		for (index = 0; index < kids->count && state->steps <= LINKS_STEPS_MAX; index++) {
			error = links_tree(state, kids->values[index], name, depth + 1, found);
			if (error == 0 || error == ENOMEM)
				return error;
		}
	}

	/* The node and its kids do not have the name. */
	return ENOENT;
}

/* Compares the bytes of two names or strings, the shorter first when one starts the other. */
static int
links_compare(
	const struct pdf_object *first,
	const struct pdf_object *second)
{
	size_t length;
	int difference;

	/* Compares the bytes both have. */
	length = first->length;
	if (second->length < length)
		length = second->length;
	difference = 0;
	if (length > 0)
		difference = memcmp(first->bytes, second->bytes, length);
	if (difference != 0)
		return difference;

	/* Orders by length when the bytes agree. */
	if (first->length < second->length)
		return -1;
	if (first->length > second->length)
		return 1;

	/* The two are the same. */
	return 0;
}

/* Adds a link over each of an annotation's areas: its quadrilaterals within its rectangle, or the rectangle. */
static int
links_place(
	struct links_state *state,
	struct pdf_object *annotation,
	const struct links_target *target)
{
	struct pdf_object *rectangle;
	struct pdf_object *quads;
	struct links_area whole;
	struct links_area area;
	double numbers[8];
	size_t added;
	size_t at;
	int error;

	/* The rectangle is four finite numbers; what is off the page is cut away. */
	error = pdf_reader_resolve_key(state->document, annotation, "Rect", &rectangle);
	if (error != 0)
		return error;
	if (rectangle->type != PDF_OBJECT_ARRAY || rectangle->count != 4)
		return ENOENT;
	error = links_numbers(state, rectangle, 0, 4, numbers);
	if (error != 0)
		return error;
	links_bound(state, numbers, 2, &whole);
	if (!(whole.left < whole.right && whole.top < whole.bottom))
		return ENOENT;

	/* A link over several lines names each line's quadrilateral. */
	error = pdf_reader_resolve_key(state->document, annotation, "QuadPoints", &quads);
	if (error != 0)
		return error;
	added = 0;
	if (quads->type == PDF_OBJECT_ARRAY && quads->count >= 8 && quads->count % 8 == 0 && quads->count <= 8 * LINKS_QUADS_MAX) {
		for (at = 0; at < quads->count; at += 8) {
			/* One that is not all numbers is passed over. */
			error = links_numbers(state, quads, at, 8, numbers);
			if (error == ENOMEM)
				return ENOMEM;
			if (error != 0)
				continue;

			/* Keeps the part of the quadrilateral inside the rectangle. */
			links_bound(state, numbers, 4, &area);
			if (area.left < whole.left)
				area.left = whole.left;
			if (area.top < whole.top)
				area.top = whole.top;
			if (area.right > whole.right)
				area.right = whole.right;
			if (area.bottom > whole.bottom)
				area.bottom = whole.bottom;
			if (!(area.left < area.right && area.top < area.bottom))
				continue;
			error = links_add(state, &area, target);
			if (error != 0)
				return error;
			added++;
		}
	}

	/* Without a usable quadrilateral the whole rectangle is the link. */
	if (added == 0) {
		error = links_add(state, &whole, target);
		if (error != 0)
			return error;
	}

	/* Succeeded: the annotation's areas are listed. */
	return 0;
}

/* Reads finite numbers from a run of an array's elements. */
static int
links_numbers(
	struct links_state *state,
	const struct pdf_object *array,
	size_t first,
	size_t count,
	double *numbers)
{
	struct pdf_object *element;
	size_t at;
	int error;

	/* Reads each element, which may be a reference. */
	for (at = 0; at < count; at++) {
		error = pdf_reader_resolve(state->document, array->values[first + at], &element);
		if (error != 0)
			return error;
		error = pdf_object_number(element, &numbers[at]);
		if (error != 0 || !isfinite(numbers[at]))
			return ENOENT;
	}

	/* Succeeded: numbers holds the values. */
	return 0;
}

/* Moves points of the page's space to the shown space and takes their rectangle, cut to the page. */
static void
links_bound(
	const struct links_state *state,
	const double *points,
	size_t count,
	struct links_area *area)
{
	const double *matrix;
	double across;
	double down;
	size_t at;

	/* Takes the extremes of the moved points. */
	matrix = state->matrix;
	for (at = 0; at < count; at++) {
		across = matrix[0] * points[2 * at] + matrix[2] * points[2 * at + 1] + matrix[4];
		down = matrix[1] * points[2 * at] + matrix[3] * points[2 * at + 1] + matrix[5];
		if (at == 0 || across < area->left)
			area->left = across;
		if (at == 0 || across > area->right)
			area->right = across;
		if (at == 0 || down < area->top)
			area->top = down;
		if (at == 0 || down > area->bottom)
			area->bottom = down;
	}

	/* Cuts it to the page as shown. */
	if (area->left < 0.0)
		area->left = 0.0;
	if (area->top < 0.0)
		area->top = 0.0;
	if (area->right > state->width)
		area->right = state->width;
	if (area->bottom > state->height)
		area->bottom = state->height;
}

/* Appends one link of an area, with its own copy of the URI; past the limit it is dropped. */
static int
links_add(
	struct links_state *state,
	const struct links_area *area,
	const struct links_target *target)
{
	struct pdf_page_links *links;
	struct pdf_link *link;
	struct pdf_link *grown;
	size_t capacity;
	size_t size;
	char *uri;

	/* A page keeps no more links than the limit. */
	links = state->links;
	if (links->count >= LINKS_MAX)
		return 0;

	/* Makes room by doubling. */
	if (links->count == state->capacity) {
		capacity = 16;
		if (state->capacity > 0)
			capacity = state->capacity * 2;
		grown = realloc(links->links, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		links->links = grown;
		state->capacity = capacity;
	}

	/* Copies the URI for this link. */
	uri = NULL;
	if (target->kind == PDF_LINK_URI) {
		size = strlen(target->uri) + 1;
		uri = malloc(size);
		if (uri == NULL)
			return ENOMEM;
		memcpy(uri, target->uri, size);
	}

	/* Fills in the link. */
	link = &links->links[links->count];
	memset(link, 0, sizeof(*link));
	link->kind = target->kind;
	link->left = area->left;
	link->top = area->top;
	link->right = area->right;
	link->bottom = area->bottom;
	link->uri = uri;
	link->page = target->page;
	link->page_top = target->page_top;
	links->count++;

	/* Succeeded: the link is listed. */
	return 0;
}
