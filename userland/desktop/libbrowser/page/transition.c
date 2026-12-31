/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The view transition of a page (https://drafts.csswg.org/css-view-transitions-1/): the script side (the
 * prelude's startViewTransition) asks the page to capture the old state, to make the new one and show the
 * pseudo-element tree, and to end; the layout and the painting read the transition from the page.
 */

#include "page/page.h"
#include "base/os-time.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * A pseudo-element's cascade lent to the style thread: the page, the element, the pseudo-element (with a view
 * transition's name, classes and siblings, and how many levels of the tree, for the view transition's), the
 * style it inherits from and the styles it writes.
 */
struct transition_pseudo_args {
	struct page *page;
	struct dom_element *element;
	int pseudo;
	const struct vm_string *name;
	const struct vm_string *classes;
	int siblings;
	int count;
	/* The name's number for the animations' clocks (-1: none), and a script's values for the pseudo-element (NULL: none). */
	int serial;
	const char *animated;
	const struct css_style *parent;
	/* The highlight of the element above (transition_highlight_work, when count is nonzero). */
	const struct css_style *above;
	struct css_style *style;
};

static void transition_end(struct page *page);
static int transition_text_copy(const struct vm_string *string, uint16_t **units, size_t *length);
static int transition_look_read(struct bind_window *window, struct dom_element *element, char **look, char **backdrop);
static int transition_text_utf8(const struct wb_units *units, char **text);
static int transition_rules_ascii(struct wb_units *out, const char *text);
static int transition_rules_selector(struct wb_units *out, const char *kind, const struct vm_string *name);
static int transition_rules_place(struct wb_units *out, const struct layout_rect *rect, const double *map);
static int transition_map_moves(const double *map);
static int transition_map_differs(const double *map, const double *other);
static int transition_rules_name(struct wb_units *out, const struct layout_transition_name *entry);
static int transition_pseudo_work(void *argument);
static int transition_highlight_work(void *argument);
static int transition_highlight_style(struct page *page, struct dom_element *element, int pseudo, const struct vm_string *name, struct css_style *style);
static int transition_vt_work(void *argument);
static int transition_pseudo(struct page *page, struct dom_element *element, int pseudo, const struct css_style *parent, struct css_style *style);


/* Ends the transition: its snapshots are freed and the page is laid out without its tree. */
static void
transition_end(
	struct page *page)
{
	if (!page->transition_on)
		return;
	page_view_transition_forget(page->motions, page->document);
	if (page->css != NULL)
		(void)css_engine_set_transition_rules(page->css, NULL, 0U);
	layout_transition_release(&page->transition);
	page->transition_on = 0;
	page->transition_arrived = 0;
	if (page->transition_broken)
		bind_window_view_transition_break(page->window, 0);
	page->transition_broken = 0;
	page->transition_generation++;
}

/* Makes the page's layout current. */
static int
transition_layout(
	struct page *page)
{
	int error;

	if (!page_needs_layout(page))
		return 0;

	/* A page whose view has given it no fonts or no size yet cannot be laid out. */
	if (page->font_paths == NULL || page->viewport_width <= 0 || page->viewport_height <= 0)
		return EINVAL;
	error = page_open_fonts(page, page->font_paths);
	if (error != 0)
		return error;
	return page_layout(page, page->viewport_width, page->viewport_height);
}

/* A copy of a string's text in memory of its own (freed by the caller).  0 or ENOMEM. */
static int
transition_text_copy(
	const struct vm_string *string,
	uint16_t **units,
	size_t *length)
{
	uint16_t *copy;
	size_t count;
	size_t index;

	count = string->length;
	copy = malloc((count + 1U) * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	for (index = 0; index < count; index++)
		copy[index] = vm_string_at(string, index);
	*units = copy;
	*length = count;
	return 0;
}

/*
 * One step of a view transition: 1 captures the old state (the root's and each named box's painting and
 * rectangle), 2 measures the new state and shows the tree, 0 ends it.  Returns whether the step was made; a
 * step that was not ends the transition.
 */
int
page_view_transition(
	void *context,
	int step)
{
	struct page *page;
	int changed;
	int error;

	page = context;
	if (step == 0) {
		transition_end(page);
		return 1;
	}
	if (step == 1) {
		transition_end(page);

		/* The layout as it is now; nothing of the transition is in it yet. */
		error = transition_layout(page);
		if (error != 0)
			return 0;
		page->transition_on = 1;
		page->transition.heap = page->heap;
		page->transition.serials = &page->transition_serial;

		/* A page that shows nothing has no old state to capture. */
		if (page->layout.root != NULL)
			error = layout_transition_measure(&page->layout, &page->transition, 1);
		if (error == 0)
			error = page_view_transition_capture(page, &page->layout, &page->transition);
		if (error == 0 && page->layout.root != NULL)
			error = page_view_transition_look(page->document, &page->transition, page->layout.root, 1, &changed);
		if (error != 0) {
			transition_end(page);
			return 0;
		}
		page->transition_generation++;
		return 1;
	}

	/* The new state: measured without the tree, then shown. */
	if (!page->transition_on)
		return 0;
	page->transition.show = 0;
	page->transition_generation++;
	error = transition_layout(page);
	if (error == 0 && page->layout.root != NULL)
		error = layout_transition_measure(&page->layout, &page->transition, 0);
	if (error == 0 && page->layout.root != NULL)
		error = page_view_transition_look(page->document, &page->transition, page->layout.root, 0, &changed);
	if (error == 0)
		error = page_view_transition_rules(&page->transition, &changed);
	if (error != 0) {
		transition_end(page);
		return 0;
	}
	page->transition.show = 1;
	page->transition_ticked = page->now;
	page->transition_generation++;
	return 1;
}

/*
 * Reads what the document's @view-transition rule says of its navigations (css_engine_navigation_transition), its
 * styles made anew first when a change of its sheets waits.  0 when it opts none in.
 */
int
page_navigation_transition(
	struct page *page,
	struct vm_string **types,
	size_t capacity,
	size_t *count)
{
	int stale;
	int error;

	*count = 0;
	stale = page->css == NULL || page->styled_sheets != page->sheets_generation || dom_change_needs_sheets(page->document);
	if (stale) {
		error = page_update_styles(page);
		if (error != 0 || page->css == NULL)
			return 0;
	}
	return css_engine_navigation_transition(page->css, types, capacity, count);
}

/*
 * Takes the page's transition, whose old state is taken, into a record that
 * names nothing of the page's heap, and ends it.  Reports 0, ENOENT when the
 * page has none or ENOMEM (the transition is ended too).
 */
int
page_transition_carry(
	struct page *page,
	struct page_transition_carried **out)
{
	struct page_transition_carried *carried;
	struct page_carried_name *name;
	struct layout_transition_name *entry;
	size_t index;
	int error;

	*out = NULL;
	if (!page->transition_on)
		return ENOENT;
	carried = calloc(1, sizeof(*carried));
	if (carried != NULL)
		carried->names = calloc(page->transition.count + 1U, sizeof(*carried->names));
	error = carried == NULL || carried->names == NULL ? ENOMEM : 0;

	/* Each name of the old state, its text copied and what it holds moved. */
	for (index = 0; error == 0 && index < page->transition.count; index++) {
		entry = &page->transition.names[index];
		if (!entry->has_old)
			continue;
		name = &carried->names[carried->count];
		error = transition_text_copy(entry->name, &name->name, &name->name_length);
		if (error == 0 && entry->classes != NULL)
			error = transition_text_copy(entry->classes, &name->classes, &name->classes_length);
		if (error != 0)
			break;
		name->is_root = entry->is_root;
		name->old_rect = entry->old_rect;
		memcpy(name->old_map, entry->old_map, sizeof(name->old_map));
		name->look = entry->look;
		name->old_backdrop = entry->old_backdrop;
		name->old_image = entry->old_image;
		entry->look = NULL;
		entry->old_backdrop = NULL;
		entry->old_image = NULL;
		carried->count++;
	}

	/* The page's own ends; what was moved goes with the record. */
	transition_end(page);
	if (error != 0) {
		page_transition_carried_release(carried);
		return error;
	}
	carried->width = page->viewport_width;
	carried->height = page->viewport_height;
	*out = carried;
	return 0;
}

/*
 * Makes a carried transition the page's, in the state after its old one was
 * taken: it waits for the page's first rendering update, which reveals it or
 * ends it.  The record is released.  Reports 0 or ENOMEM.
 */
int
page_transition_arrive(
	struct page *page,
	struct page_transition_carried *carried)
{
	struct page_carried_name *name;
	struct layout_transition_name *entries;
	struct layout_transition_name *entry;
	size_t index;

	transition_end(page);
	entries = calloc(carried->count + 1U, sizeof(*entries));
	if (entries == NULL) {
		page_transition_carried_release(carried);
		return ENOMEM;
	}
	page->transition.names = entries;
	page->transition.capacity = carried->count + 1U;
	page->transition.heap = page->heap;
	page->transition.serials = &page->transition_serial;
	page->transition_on = 1;

	/* Each name, an atom of the page's heap, with what it holds moved to it. */
	for (index = 0; index < carried->count; index++) {
		name = &carried->names[index];
		entry = &entries[page->transition.count];
		entry->name = vm_atom_from_units(page->heap, name->name, name->name_length);
		if (name->classes != NULL)
			entry->classes = vm_atom_from_units(page->heap, name->classes, name->classes_length);
		if (entry->name == NULL || (name->classes != NULL && entry->classes == NULL)) {
			transition_end(page);
			page_transition_carried_release(carried);
			return ENOMEM;
		}
		entry->is_root = name->is_root;
		entry->has_old = 1;
		entry->old_rect = name->old_rect;
		memcpy(entry->old_map, name->old_map, sizeof(entry->old_map));
		entry->look = name->look;
		entry->old_backdrop = name->old_backdrop;
		entry->old_image = name->old_image;
		name->look = NULL;
		name->old_backdrop = NULL;
		name->old_image = NULL;
		page->transition.count++;
	}
	page->transition_arrived = 1;
	page->transition_began = carried->began;
	page->transition_width = carried->width;
	page->transition_height = carried->height;
	page->transition_generation++;
	page_transition_carried_release(carried);

	/* The first rendering update is to run even where nothing listens. */
	if (page->window != NULL)
		bind_window_reveal_transition(page->window);
	return 0;
}

/* Releases a carried transition and what it still holds (NULL: nothing). */
void
page_transition_carried_release(
	struct page_transition_carried *carried)
{
	size_t index;

	if (carried == NULL)
		return;
	for (index = 0; carried->names != NULL && index < carried->count; index++) {
		free(carried->names[index].name);
		free(carried->names[index].classes);
		free(carried->names[index].look);
		free(carried->names[index].old_backdrop);
		paint_picture_release(carried->names[index].old_image);
	}
	free(carried->names);
	free(carried);
}

/*
 * Decides at the page's first rendering update whether its carried
 * transition is revealed: in time, in a viewport of the size its pictures
 * were taken in, into a document that opts in.  1 with the types of its
 * rule, or 0 and the transition ends.
 */
int
page_transition_reveal(
	void *context,
	struct vm_string **types,
	size_t capacity,
	size_t *count)
{
	struct page *page;
	uint64_t now;
	int opted;

	page = context;
	*count = 0;
	if (!page->transition_arrived || !page->transition_on || page->transition.show)
		return 0;
	now = wb_os_monotonic_ns() / 1000000U;
	opted = page_navigation_transition(page, types, capacity, count);
	if (now - page->transition_began >= PAGE_TRANSITION_REVEAL_MS || page->viewport_width != page->transition_width ||
	    page->viewport_height != page->transition_height || !opted) {
		(void)page_view_transition(page, 0);
		return 0;
	}
	return 1;
}

/* The milliseconds left until a carried transition not revealed yet is given up (0: it is due), or -1 with none. */
int
page_transition_timeout(
	const struct page *page)
{
	uint64_t now;
	uint64_t passed;

	if (!page->transition_arrived || !page->transition_on || page->transition.show)
		return -1;
	now = wb_os_monotonic_ns() / 1000000U;
	passed = now - page->transition_began;
	if (passed >= PAGE_TRANSITION_REVEAL_MS)
		return 0;
	return (int)(PAGE_TRANSITION_REVEAL_MS - passed);
}

/* Ends a carried transition not revealed in time: 1 when it has just ended. */
int
page_transition_expire(
	struct page *page)
{
	int left;

	left = page_transition_timeout(page);
	if (left != 0)
		return 0;
	(void)page_view_transition(page, 0);
	return 1;
}

/*
 * Takes the pictures of a transition's old state from its laid out tree (the page's own or a frame's): the root's and
 * each named box's, with the latest scenes of the frames of other agents they show.  Reports 0, E2BIG (more names or
 * memory than a transition takes, which is then to be skipped), ENOMEM or the painting's error.
 */
int
page_view_transition_capture(
	struct page *page,
	const struct layout_tree *tree,
	struct layout_transition *transition)
{
	struct layout_transition_name *entry;
	const struct layout_box *box;
	paint_frame_lookup lookup;
	size_t room;
	size_t index;
	int error;

	if (transition->count > PAGE_TRANSITION_NAMES_MAX)
		return E2BIG;
	lookup = NULL;
	if (page->frame_calls != NULL)
		lookup = page->frame_calls->remote_scene;

	/* Each name's picture, of what is left of the memory a transition takes. */
	room = PAGE_TRANSITION_BYTES_MAX;
	for (index = 0; index < transition->count; index++) {
		entry = &transition->names[index];
		box = NULL;
		if (!entry->is_root) {
			box = layout_transition_box(transition, tree->root, entry->name, 0);
			if (box == NULL)
				continue;
		}
		error = paint_transition_capture(tree, transition, box, lookup, page->frame_calls_context, room, &entry->old_image);
		if (error != 0)
			return error;
		room -= entry->old_image->bytes;
	}
	return 0;
}

/* Sets what a script's animation of a pseudo-element of a name gives now (empty text: nothing), and has the page laid out again. */
void
page_view_transition_style(
	void *context,
	int pseudo,
	const struct vm_string *name,
	const char *text)
{
	struct page *page;
	struct layout_transition_name *entry;
	char *slot;

	page = context;
	if (!page->transition_on || pseudo < CSS_PSEUDO_ELEMENT_VT_GROUP || pseudo > CSS_PSEUDO_ELEMENT_VT_NEW)
		return;
	entry = layout_transition_find(&page->transition, name);
	if (entry == NULL)
		return;
	slot = entry->animated[pseudo - CSS_PSEUDO_ELEMENT_VT_GROUP];
	if (strncmp(slot, text, sizeof(entry->animated[0])) == 0)
		return;
	strncpy(slot, text, sizeof(entry->animated[0]) - 1U);
	slot[sizeof(entry->animated[0]) - 1U] = '\0';
	page->transition_generation++;
}

/*
 * Has a shown tree laid out again for the page's time, as a frame's update of the animations does (its pseudo-elements'
 * animations move it); whether the tree is shown.
 */
int
page_view_transition_tick(
	struct page *page)
{
	if (!page->transition_on || !page->transition.show)
		return 0;
	if (page->now != page->transition_ticked) {
		page->transition_ticked = page->now;
		page->transition_frame++;
	}
	return 1;
}

/* Forgets the animations of the view transition pseudo-elements of a document's root element in a table (NULL: none). */
void
page_view_transition_forget(
	struct css_motions *motions,
	const struct dom_document *document)
{
	const struct dom_node *child;

	if (motions == NULL || document == NULL)
		return;
	for (child = document->node.first_child; child != NULL; child = child->next) {
		if (child->type == DOM_ELEMENT)
			css_motions_forget_transition(motions, (const struct dom_element *)child);
	}
}

/*
 * Gives the text of a view transition's pseudo-element by the number the motions keep it by (CSS_PSEUDO_NAMED), of the
 * transition of an element's document: "::view-transition", or the name escaped in the parentheses of its kind.  Returns
 * ENOENT when no transition of the document has the number.
 */
int
page_view_transition_pseudo_name(
	void *context,
	const struct dom_element *element,
	int pseudo,
	struct wb_units *units)
{
	static const char *const kinds[] = { "group", "image-pair", "old", "new" };
	const struct layout_transition *transition;
	const struct layout_transition_name *entry;
	struct page *page;
	char text[48];
	size_t index;
	size_t at;
	uint32_t serial;
	int kind;
	int error;

	page = context;
	kind = CSS_PSEUDO_KIND(pseudo);
	serial = (uint32_t)pseudo >> 8;
	transition = NULL;
	if (element->node.document != page->document)
		transition = page_frame_transition(page, element->node.document);
	else if (page->transition_on)
		transition = &page->transition;
	if (transition == NULL || kind < CSS_PSEUDO_ELEMENT_VT_ROOT || kind > CSS_PSEUDO_ELEMENT_VT_NEW)
		return ENOENT;

	/* The whole tree's has no name. */
	entry = NULL;
	for (index = 0; kind != CSS_PSEUDO_ELEMENT_VT_ROOT && index < transition->count; index++) {
		if (transition->names[index].serial == serial) {
			entry = &transition->names[index];
			break;
		}
	}
	if (kind != CSS_PSEUDO_ELEMENT_VT_ROOT && (entry == NULL || entry->name == NULL))
		return ENOENT;
	if (kind == CSS_PSEUDO_ELEMENT_VT_ROOT)
		(void)snprintf(text, sizeof(text), "::view-transition");
	else
		(void)snprintf(text, sizeof(text), "::view-transition-%s(", kinds[kind - CSS_PSEUDO_ELEMENT_VT_GROUP]);
	error = 0;
	for (at = 0; error == 0 && text[at] != '\0'; at++)
		error = wb_units_append_code_point(units, (uint32_t)(unsigned char)text[at]);
	if (error != 0 || entry == NULL)
		return error;
	error = css_serialize_ident(entry->name, units);
	if (error == 0)
		error = wb_units_append_code_point(units, ')');
	return error;
}

/*
 * Brings the shown tree to where the named boxes of the new state are in the page's layout, as each update of the
 * rendering does: the group of a box that grew or moved since goes to its new rectangle, and its new image has the shape
 * of what the box is now (its content is painted live, and would be squeezed into the old shape).  Returns whether a
 * rectangle changed; the page is to be laid out again then, for the boxes of the tree alone.  A named box split into
 * fragments cannot be shown so: the transition is then to be skipped, which the window does after its rendering update.
 */
int
page_view_transition_follow(
	struct page *page)
{
	struct layout_transition_name *entry;
	const struct layout_box *box;
	struct layout_rect rect;
	double map[9];
	size_t index;
	int looked;
	int changed;
	int moved;
	int error;

	/* Only a tree that is shown, over a layout that stands. */
	if (!page->transition_on || !page->transition.show || !page->laid_out || page->layout.root == NULL)
		return 0;

	/* Each name of the new state but the root's, which is the viewport (one whose box is gone keeps the last it had). */
	moved = 0;
	for (index = 0; index < page->transition.count; index++) {
		entry = &page->transition.names[index];
		if (!entry->has_new || entry->new_is_root)
			continue;
		box = layout_transition_live_box(&page->transition, page->layout.root, entry);
		if (box != NULL && box->fragmented && !page->transition_broken && page->window != NULL) {
			page->transition_broken = 1;
			bind_window_view_transition_break(page->window, 1);
		}
		if (box == NULL || box->fragmented || !layout_transition_map(&page->layout, box, map, &rect))
			continue;
		changed = transition_map_differs(map, entry->new_map);
		if (!changed && rect.width == entry->new_rect.width && rect.height == entry->new_rect.height)
			continue;
		entry->new_rect = rect;
		memcpy(entry->new_map, map, sizeof(map));
		moved = 1;
	}

	/*
	 * A group whose element moved takes its new place by the rules, with what is captured with it as it is now (no memory keeps
	 * the rules it had).  Only the boxes of the tree read the rules: the others may be taken from this layout, as when the time moves.
	 */
	if (moved) {
		error = page_view_transition_look(page->document, &page->transition, page->layout.root, 0, &looked);
		if (error == 0)
			(void)page_view_transition_rules(&page->transition, &changed);
		page->transition_frame++;
	}
	return moved;
}

/*
 * Reads what a transition's rules take of the elements that have the names (their computed style as it is now): with old_state the
 * old state's, and its backdrop-filter apart; without it the new state's, in place of what stood.  root is the box tree the names
 * are in, of the document.  Gives in changed whether what stood changed.  0 or ENOMEM.
 */
int
page_view_transition_look(
	struct dom_document *document,
	struct layout_transition *transition,
	const struct layout_box *root,
	int old_state,
	int *changed)
{
	struct layout_transition_name *entry;
	struct dom_element **elements;
	const struct layout_box *box;
	struct dom_node *child;
	char *look;
	char *backdrop;
	size_t index;
	int error;

	*changed = 0;
	if (document->view == NULL || transition->count == 0U)
		return 0;

	/* The elements first: reading a style may lay the document out again, which frees the boxes. */
	elements = calloc(transition->count, sizeof(*elements));
	if (elements == NULL)
		return ENOMEM;
	for (index = 0; index < transition->count; index++) {
		entry = &transition->names[index];
		if (!(old_state ? entry->has_old : entry->has_new))
			continue;
		if (old_state ? entry->is_root : entry->new_is_root) {
			for (child = document->node.first_child; child != NULL && child->type != DOM_ELEMENT; child = child->next)
				;
			elements[index] = (struct dom_element *)child;
		} else {
			box = layout_transition_box(transition, root, entry->name, 0);
			if (box != NULL && box->node_element)
				elements[index] = (struct dom_element *)box->node;
		}
	}

	/* Then each one's style. */
	error = 0;
	for (index = 0; error == 0 && index < transition->count; index++) {
		if (elements[index] == NULL)
			continue;
		entry = &transition->names[index];
		look = NULL;
		backdrop = NULL;
		error = transition_look_read(document->view, elements[index], &look, &backdrop);
		if (error != 0)
			break;
		if (entry->look == NULL || strcmp(entry->look, look) != 0)
			*changed = 1;
		free(entry->look);
		entry->look = look;
		if (old_state) {
			free(entry->old_backdrop);
			entry->old_backdrop = backdrop;
		} else {
			free(backdrop);
		}
	}
	free(elements);
	return error;
}

/*
 * Makes the user agent's rules of the names of a shown transition (css-view-transitions, "setup transition pseudo-elements"):
 * each group at its new place with what was captured of it, and for a name with both states a group animation from the old place,
 * the two images blending as plus-lighter and isolated in their pair.  Gives in changed whether they differ from the ones that stood,
 * which they replace.  0 or ENOMEM.
 */
int
page_view_transition_rules(
	struct layout_transition *transition,
	int *changed)
{
	const struct layout_transition_name *entry;
	const struct layout_rect *rect;
	const double *map;
	struct wb_units out;
	uint16_t *units;
	size_t index;
	int error;

	*changed = 0;
	wb_units_init(&out);
	error = 0;
	for (index = 0; error == 0 && index < transition->count; index++) {
		entry = &transition->names[index];
		if (entry->name == NULL || (!entry->has_old && !entry->has_new))
			continue;

		/* The group, at the size and place of the new state (or of the old one with no new), with the captured properties. */
		rect = entry->has_new ? &entry->new_rect : &entry->old_rect;
		map = entry->has_new ? entry->new_map : entry->old_map;
		error = transition_rules_selector(&out, "group", entry->name);
		if (error == 0)
			error = transition_rules_place(&out, rect, map);
		if (error == 0)
			error = transition_rules_ascii(&out, " ");
		if (error == 0 && entry->look != NULL)
			error = transition_rules_ascii(&out, entry->look);
		if (error == 0)
			error = transition_rules_ascii(&out, "}\n");

		/* Both states: the group moves from the old one, and the images blend; with one, its image fades. */
		if (error == 0 && entry->has_old && entry->has_new) {
			error = transition_rules_name(&out, entry);
		} else if (error == 0) {
			error = transition_rules_selector(&out, entry->has_old ? "old" : "new", entry->name);
			if (error == 0)
				error = transition_rules_ascii(&out, entry->has_old ?
				    "animation-name: -ua-view-transition-fade-out; }\n" : "animation-name: -ua-view-transition-fade-in; }\n");
		}
	}

	/* The same rules as before stand. */
	if (error == 0 && (out.length != transition->rules_length ||
	    (out.length != 0U && memcmp(out.data, transition->rules, out.length * sizeof(*out.data)) != 0))) {
		units = NULL;
		if (out.length != 0U) {
			units = malloc(out.length * sizeof(*units));
			if (units == NULL)
				error = ENOMEM;
		}
		if (error == 0) {
			if (out.length != 0U)
				memcpy(units, out.data, out.length * sizeof(*units));
			free(transition->rules);
			transition->rules = units;
			transition->rules_length = out.length;
			*changed = 1;
		}
	}
	wb_units_release(&out);
	return error;
}

/*
 * Gives the user agent's rules of the view transition shown in a document of the page, its own or a frame's (length 0: none)
 * (bind_host.view_transition_rules).
 */
void
page_view_transition_rules_shown(
	void *context,
	const struct dom_document *document,
	const uint16_t **units,
	size_t *length)
{
	const struct layout_transition *transition;
	struct page *page;

	page = context;
	transition = NULL;
	if (document != page->document)
		transition = page_frame_transition(page, document);
	else if (page->transition_on)
		transition = &page->transition;

	/* Only a tree that is shown has rules. */
	*units = NULL;
	*length = 0;
	if (transition != NULL && transition->show) {
		*units = transition->rules;
		*length = transition->rules_length;
	}
}

/*
 * Appends the two keyframes of an @keyframes rule of the user agent for a view transition pseudo-element of an element's document
 * (bind_host.view_transition_keyframes): the fade, the blending, or the animation of a name's group.  ENOENT for any other name.
 */
int
page_view_transition_keyframes(
	void *context,
	const struct dom_element *element,
	const struct vm_string *name,
	struct wb_units *units)
{
	static const char prefix[] = "-ua-view-transition-group-anim-";
	const struct layout_transition *transition;
	const struct layout_transition_name *entry;
	const char *fixed;
	const char *backdrop;
	struct page *page;
	size_t length;
	size_t index;
	size_t at;
	int error;

	/* The fade and the blending are the same for every name. */
	fixed = NULL;
	if (vm_string_equal_ascii(name, "-ua-view-transition-fade-out"))
		fixed = "opacity: 1\nopacity: 0";
	else if (vm_string_equal_ascii(name, "-ua-view-transition-fade-in"))
		fixed = "opacity: 0\nopacity: 1";
	else if (vm_string_equal_ascii(name, "-ua-mix-blend-mode-plus-lighter"))
		fixed = "mix-blend-mode: plus-lighter\nmix-blend-mode: plus-lighter";
	if (fixed != NULL) {
		error = transition_rules_ascii(units, fixed);
		return error;
	}

	/* A group's: the name after the prefix. */
	length = sizeof(prefix) - 1U;
	if (name->length < length)
		return ENOENT;
	for (at = 0; at < length; at++) {
		if (vm_string_at(name, at) != (uint16_t)(unsigned char)prefix[at])
			return ENOENT;
	}
	page = context;
	transition = NULL;
	if (element->node.document != page->document)
		transition = page_frame_transition(page, element->node.document);
	else if (page->transition_on)
		transition = &page->transition;
	entry = NULL;
	for (index = 0; transition != NULL && entry == NULL && index < transition->count; index++) {
		if (transition->names[index].name == NULL || transition->names[index].name->length != name->length - length)
			continue;
		for (at = 0; at < transition->names[index].name->length; at++) {
			if (vm_string_at(transition->names[index].name, at) != vm_string_at(name, length + at))
				break;
		}
		if (at == transition->names[index].name->length)
			entry = &transition->names[index];
	}
	if (entry == NULL || !entry->has_old || !entry->has_new)
		return ENOENT;

	/* From the old state, to the new one (backdrop-filter is the last of the captured declarations). */
	error = transition_rules_place(units, &entry->old_rect, entry->old_map);
	if (error == 0)
		error = transition_rules_ascii(units, " backdrop-filter: ");
	if (error == 0)
		error = transition_rules_ascii(units, entry->old_backdrop != NULL ? entry->old_backdrop : "none");
	if (error == 0)
		error = transition_rules_ascii(units, "\n");
	if (error == 0)
		error = transition_rules_place(units, &entry->new_rect, entry->new_map);
	backdrop = entry->look != NULL ? strstr(entry->look, "backdrop-filter: ") : NULL;
	if (error == 0 && backdrop != NULL)
		error = transition_rules_ascii(units, " ");
	if (error == 0 && backdrop != NULL)
		error = transition_rules_ascii(units, backdrop);
	return error;
}

/*
 * Writes the declarations of the captured properties of an element (css-view-transitions, "capture the old state"), backdrop-filter
 * last, and gives its value apart.  A property the element lists no value of is left out.
 */
static int
transition_look_read(
	struct bind_window *window,
	struct dom_element *element,
	char **look,
	char **backdrop)
{
	static const char *const properties[] = {
		"writing-mode", "direction", "text-orientation", "mix-blend-mode", "color-scheme", "backdrop-filter"
	};
	struct wb_units text;
	struct wb_units value;
	size_t index;
	int error;

	wb_units_init(&text);
	wb_units_init(&value);
	error = 0;
	for (index = 0; error == 0 && index < sizeof(properties) / sizeof(properties[0]); index++) {
		wb_units_clear(&value);
		error = bind_computed_text(window, element, properties[index], &value);
		if (error != 0 || value.length == 0U)
			continue;
		error = transition_rules_ascii(&text, properties[index]);
		if (error == 0)
			error = transition_rules_ascii(&text, ": ");
		if (error == 0)
			error = wb_units_append(&text, value.data, value.length);
		if (error == 0)
			error = transition_rules_ascii(&text, "; ");
	}

	/* backdrop-filter's value apart, the last one read. */
	if (error == 0)
		error = transition_text_utf8(&value, backdrop);
	if (error == 0)
		error = transition_text_utf8(&text, look);
	if (error != 0) {
		free(*backdrop);
		*backdrop = NULL;
	}
	wb_units_release(&text);
	wb_units_release(&value);
	return error;
}

/* Makes an allocated UTF-8 text of some units. */
static int
transition_text_utf8(
	const struct wb_units *units,
	char **text)
{
	struct wb_buffer buffer;
	int error;

	wb_buffer_init(&buffer);
	error = wb_units_to_utf8(units->data, units->length, &buffer);
	if (error == 0) {
		*text = strdup(wb_buffer_string(&buffer));
		if (*text == NULL)
			error = ENOMEM;
	}
	wb_buffer_release(&buffer);
	return error;
}

/* Appends a UTF-8 text to units. */
static int
transition_rules_ascii(
	struct wb_units *out,
	const char *text)
{
	int error;

	error = wb_utf8_to_units((const unsigned char *)text, strlen(text), out);
	return error;
}

/* Appends the selector of a name's pseudo-element of a kind, and the start of its rule. */
static int
transition_rules_selector(
	struct wb_units *out,
	const char *kind,
	const struct vm_string *name)
{
	int error;

	error = transition_rules_ascii(out, ":root::view-transition-");
	if (error == 0)
		error = transition_rules_ascii(out, kind);
	if (error == 0)
		error = transition_rules_ascii(out, "(");
	if (error == 0)
		error = css_serialize_ident(name, out);
	if (error == 0)
		error = transition_rules_ascii(out, ") { ");
	return error;
}

/*
 * Appends the declarations of a group's size and place: the matrix that puts its border box where it is seen.  The map is from the
 * box's top left; the matrix written is that about the middle of the box, which the initial transform-origin is, so that the group
 * keeps that origin (an author's transform turns about it, and an author's margin and border leave the captured box where it is).
 */
static int
transition_rules_place(
	struct wb_units *out,
	const struct layout_rect *rect,
	const double *map)
{
	char text[512];
	double m[9];
	double half_x;
	double half_y;
	int index;
	int row;
	int column;
	int error;

	/* The middle of the box, from its top left. */
	half_x = (double)layout_to_px(rect->width) / 2.0;
	half_y = (double)layout_to_px(rect->height) / 2.0;

	/* The map of a point measured from the middle: the middle is added before it, */
	memcpy(m, map, sizeof(m));
	for (row = 0; row < 3; row++)
		m[row * 3 + 2] += half_x * m[row * 3] + half_y * m[row * 3 + 1];

	/* and taken off after it (by the divisor's share, where there is a perspective). */
	for (column = 0; column < 3; column++) {
		m[column] -= half_x * m[6 + column];
		m[3 + column] -= half_y * m[6 + column];
	}

	/* Roundings of the arithmetic are none. */
	for (index = 0; index < 9; index++) {
		if (fabs(m[index]) < 1e-7)
			m[index] = 0.0;
	}

	/* A move or a matrix in the plane is matrix(); a perspective needs matrix3d(), flat in depth. */
	if (transition_map_moves(map)) {
		(void)snprintf(text, sizeof(text), "width: %.9gpx; height: %.9gpx; transform: matrix(1, 0, 0, 1, %.9g, %.9g);",
		    (double)layout_to_px(rect->width), (double)layout_to_px(rect->height), m[2], m[5]);
	} else if (m[6] == 0.0 && m[7] == 0.0) {
		(void)snprintf(text, sizeof(text), "width: %.9gpx; height: %.9gpx; transform: matrix(%.9g, %.9g, %.9g, %.9g, %.9g, %.9g);",
		    (double)layout_to_px(rect->width), (double)layout_to_px(rect->height), m[0], m[3], m[1], m[4], m[2], m[5]);
	} else {
		(void)snprintf(text, sizeof(text),
		    "width: %.9gpx; height: %.9gpx; transform: matrix3d(%.9g, %.9g, 0, %.9g, %.9g, %.9g, 0, %.9g, 0, 0, 1, 0, %.9g, %.9g, 0, %.9g);",
		    (double)layout_to_px(rect->width), (double)layout_to_px(rect->height), m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]);
	}
	error = transition_rules_ascii(out, text);
	return error;
}

/* Tells whether a map only moves. */
static int
transition_map_moves(
	const double *map)
{
	return fabs(map[0] - 1.0) < 1e-6 && fabs(map[4] - 1.0) < 1e-6 && fabs(map[8] - 1.0) < 1e-6 &&
	    fabs(map[1]) < 1e-6 && fabs(map[3]) < 1e-6 && fabs(map[6]) < 1e-9 && fabs(map[7]) < 1e-9;
}

/* Tells whether two maps put a box apart: a move of more than a layout unit, or any other change past a rounding. */
static int
transition_map_differs(
	const double *map,
	const double *other)
{
	int index;

	for (index = 0; index < 9; index++) {
		if (fabs(map[index] - other[index]) > (index == 2 || index == 5 ? 1.0 / LAYOUT_UNIT : 1e-6))
			return 1;
	}
	return 0;
}

/* Appends the rules of a name with both states: the group's animation from the old one, and the images' blending and isolation. */
static int
transition_rules_name(
	struct wb_units *out,
	const struct layout_transition_name *entry)
{
	static const char *const images[] = { "old", "new" };
	static const char *const fades[] = { "out", "in" };
	struct wb_units animation;
	struct wb_units escaped;
	size_t index;
	int error;

	/* The animation's name, after the prefix, written as an identifier. */
	wb_units_init(&animation);
	wb_units_init(&escaped);
	error = transition_rules_ascii(&animation, "-ua-view-transition-group-anim-");
	for (index = 0; error == 0 && index < entry->name->length; index++)
		error = wb_units_append_code_point(&animation, vm_string_at(entry->name, index));
	if (error == 0)
		error = css_serialize_ident_units(animation.data, animation.length, &escaped);

	/* The group's animation, from the old place. */
	if (error == 0)
		error = transition_rules_selector(out, "group", entry->name);
	if (error == 0)
		error = transition_rules_ascii(out, "animation-name: ");
	if (error == 0)
		error = wb_units_append(out, escaped.data, escaped.length);
	if (error == 0)
		error = transition_rules_ascii(out, "; }\n@keyframes ");
	if (error == 0)
		error = wb_units_append(out, escaped.data, escaped.length);
	if (error == 0)
		error = transition_rules_ascii(out, " { from { ");
	if (error == 0)
		error = transition_rules_place(out, &entry->old_rect, entry->old_map);
	if (error == 0)
		error = transition_rules_ascii(out, " backdrop-filter: ");
	if (error == 0)
		error = transition_rules_ascii(out, entry->old_backdrop != NULL ? entry->old_backdrop : "none");
	if (error == 0)
		error = transition_rules_ascii(out, "; } }\n");

	/* The images fade and blend, and their pair is isolated. */
	for (index = 0; error == 0 && index < 2U; index++) {
		error = transition_rules_selector(out, images[index], entry->name);
		if (error == 0)
			error = transition_rules_ascii(out, "animation-name: -ua-view-transition-fade-");
		if (error == 0)
			error = transition_rules_ascii(out, fades[index]);
		if (error == 0)
			error = transition_rules_ascii(out, ", -ua-mix-blend-mode-plus-lighter; }\n");
	}
	if (error == 0)
		error = transition_rules_selector(out, "image-pair", entry->name);
	if (error == 0)
		error = transition_rules_ascii(out, "isolation: isolate; }\n");
	wb_units_release(&animation);
	wb_units_release(&escaped);
	return error;
}

/*
 * Computes the style of a view transition pseudo-element of the root element, each inheriting from the one
 * above it (the group's classes are the entry's of the name when there is a transition).
 */
int
page_vt_pseudo_style(
	void *context,
	struct dom_element *element,
	int pseudo,
	const struct vm_string *name,
	struct css_style *style)
{
	struct transition_pseudo_args args;
	struct page *page;
	struct css_style *chain;
	const struct layout_transition_name *entry;
	const struct vm_string *classes;
	size_t first;
	size_t last;
	size_t index;
	uint32_t lookups;
	int highlight;
	uint32_t met;
	int siblings;
	int count;
	int changed;
	int error;

	page = page_of_document(context, element->node.document);

	/*
	 * ::before, ::after, ::first-letter, ::first-line and ::marker of any element: the cascade's style for the
	 * pseudo-element, inheriting from the element's (which needs no new layout; the used values of a ::before's or
	 * an ::after's box are read from the layout).
	 */
	if (pseudo == CSS_PSEUDO_ELEMENT_BEFORE || pseudo == CSS_PSEUDO_ELEMENT_AFTER ||
	    pseudo == CSS_PSEUDO_ELEMENT_FIRST_LETTER || pseudo == CSS_PSEUDO_ELEMENT_FIRST_LINE ||
	    pseudo == CSS_PSEUDO_ELEMENT_MARKER || pseudo == CSS_PSEUDO_ELEMENT_BACKDROP) {
		chain = malloc(sizeof(*chain));
		if (chain == NULL)
			return ENOMEM;
		error = page_cascaded_style(page, element, chain);
		if (error != 0) {
			free(chain);
			return error;
		}
		lookups = css_engine_container_lookups(page->css);
		error = transition_pseudo(page, element, pseudo, chain, style);

		/* A pseudo-element's style that met a query container is computed again after the layout gives it its size. */
		changed = page_needs_layout(page);
		met = css_engine_container_lookups(page->css);
		if (error == 0 && changed && met != lookups) {
			error = page_computed_style(page, element, chain);
			if (error == 0)
				error = transition_pseudo(page, element, pseudo, chain, style);
		}
		free(chain);
		return error;
	}
	highlight = css_pseudo_is_highlight(pseudo);
	if (highlight)
		return transition_highlight_style(page, element, pseudo, name, style);
	if (element != (struct dom_element *)page->document->node.first_child && element->node.parent != &page->document->node)
		return ENOENT;
	chain = malloc(5U * sizeof(*chain));
	if (chain == NULL)
		return ENOMEM;
	error = page_computed_style(page, element, &chain[0]);
	classes = NULL;
	if (error == 0 && page->transition_on) {
		entry = layout_transition_find(&page->transition, name);
		if (entry != NULL)
			classes = entry->classes;
	}
	/* The root, the group and the pair come before an old or new image; each is the parent of the next. */
	count = pseudo <= CSS_PSEUDO_ELEMENT_VT_PAIR ? pseudo - CSS_PSEUDO_ELEMENT_VT_ROOT + 1 : 4;
	siblings = CSS_VT_FIRST | CSS_VT_LAST;
	if (page->transition_on) {
		first = page->transition.count;
		last = 0;
		for (index = 0; index < page->transition.count; index++) {
			if (!page->transition.names[index].has_old && !page->transition.names[index].has_new)
				continue;
			if (first == page->transition.count)
				first = index;
			last = index;
		}
		entry = layout_transition_find(&page->transition, name);
		if (entry != NULL && pseudo == CSS_PSEUDO_ELEMENT_VT_GROUP)
			siblings = (entry == &page->transition.names[first] ? CSS_VT_FIRST : 0) | (entry == &page->transition.names[last] ? CSS_VT_LAST : 0);
		/* An image the name does not have yet is still told by its other: the new one follows an old one, the old one precedes a new one. */
		if (entry != NULL && entry->has_new && pseudo == CSS_PSEUDO_ELEMENT_VT_OLD)
			siblings = CSS_VT_FIRST;
		if (entry != NULL && entry->has_old && pseudo == CSS_PSEUDO_ELEMENT_VT_NEW)
			siblings = CSS_VT_LAST;
	}
	/* The rules of the shown tree's names, none before it is shown. */
	if (error == 0 && page->css != NULL) {
		if (page->transition_on && page->transition.show)
			error = css_engine_set_transition_rules(page->css, page->transition.rules, page->transition.rules_length);
		else
			error = css_engine_set_transition_rules(page->css, NULL, 0U);
	}
	/* The levels of the tree down to the pseudo-element, on the style thread. */
	if (error == 0) {
		args.page = page;
		args.element = element;
		args.pseudo = pseudo;
		args.name = name;
		args.classes = classes;
		args.siblings = siblings;
		args.count = count;

		/* While the tree is shown, the animations' clocks give the values, and a script's animations are applied too. */
		args.serial = -1;
		args.animated = NULL;
		entry = page->transition_on && page->transition.show && name != NULL ? layout_transition_find(&page->transition, name) : NULL;
		if (entry != NULL && (entry->has_old || entry->has_new)) {
			args.serial = (int)entry->serial;
			if (pseudo >= CSS_PSEUDO_ELEMENT_VT_GROUP && entry->animated[pseudo - CSS_PSEUDO_ELEMENT_VT_GROUP][0] != '\0')
				args.animated = entry->animated[pseudo - CSS_PSEUDO_ELEMENT_VT_GROUP];
		} else if (pseudo == CSS_PSEUDO_ELEMENT_VT_ROOT && page->transition_on && page->transition.show) {
			args.serial = 0;
		}
		args.parent = NULL;
		args.style = chain;
		error = page_lend(page, transition_vt_work, &args);
	}
	if (error == 0)
		*style = chain[count];

	free(chain);
	return error;
}

/* Tells the style engine whether a view transition is active and its types, and has the page styled again. */
void
page_view_transition_active(
	void *context,
	int active,
	struct vm_string **types,
	size_t count)
{
	struct page *page;
	size_t index;

	page = context;
	page->vt_active = active;
	page->vt_type_count = 0;
	for (index = 0; index < count && index < 8U; index++)
		page->vt_types[page->vt_type_count++] = types[index];
	if (page->css != NULL) {
		css_engine_set_view_transition(page->css, active, page->vt_types, page->vt_type_count);
		css_engine_forget_styles(page->css);
	}
	if (page->query_css != NULL)
		css_engine_set_view_transition(page->query_css, active, page->vt_types, page->vt_type_count);
	dom_note_change(&page->document->node, DOM_CHANGE_DOCUMENT, NULL, NULL);
}

/* Computes a pseudo-element's style from its element's, on the style thread. */
static int
transition_pseudo(
	struct page *page,
	struct dom_element *element,
	int pseudo,
	const struct css_style *parent,
	struct css_style *style)
{
	struct transition_pseudo_args args;
	int error;

	/* The cascade, lent. */
	memset(&args, 0, sizeof(args));
	args.page = page;
	args.element = element;
	args.pseudo = pseudo;
	args.parent = parent;
	args.style = style;
	error = page_lend(page, transition_pseudo_work, &args);
	if (error != 0)
		return error;

	/* Succeeded: the style. */
	return 0;
}

/* Computes a ::before's or an ::after's style (a work lent by transition_pseudo). */
static int
transition_pseudo_work(
	void *argument)
{
	struct transition_pseudo_args *args;
	int error;

	/* The cascade of the pseudo-element. */
	args = argument;
	error = css_engine_compute_pseudo(args->page->css, args->element, args->pseudo, args->parent, args->style);
	if (error != 0)
		return error;

	/* Succeeded: the style. */
	return 0;
}

/*
 * Computes the style of an element's ::highlight() of a name, which inherits from the same highlight of the elements above it:
 * each of them from the outermost down, on the flat tree.  0, ENOENT for an element outside the document, or ENOMEM.
 */
static int
transition_highlight_style(
	struct page *page,
	struct dom_element *element,
	int pseudo,
	const struct vm_string *name,
	struct css_style *style)
{
	struct transition_pseudo_args args;
	struct css_style *chain;
	struct dom_element *ancestor;
	struct dom_node *walk;
	struct wb_vector ancestors;
	size_t index;
	int error;

	/* The element and the elements above it, the nearest first. */
	wb_vector_init(&ancestors, sizeof(struct dom_element *));
	error = 0;
	for (walk = &element->node; error == 0 && walk != NULL && walk->type != DOM_DOCUMENT; walk = dom_flat_parent_assigned(walk)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		ancestor = (struct dom_element *)walk;
		error = wb_vector_push(&ancestors, &ancestor);
	}
	if (error == 0 && walk != &page->document->node)
		error = ENOENT;

	/* The element's style, and the highlight of the element above, which each level inherits from. */
	chain = NULL;
	if (error == 0) {
		chain = malloc(2U * sizeof(*chain));
		if (chain == NULL)
			error = ENOMEM;
	}

	/* From the outermost down; the last one computed is the element's. */
	memset(&args, 0, sizeof(args));
	args.page = page;
	args.pseudo = pseudo;
	args.name = name;
	args.style = style;
	for (index = ancestors.count; error == 0 && index != 0; index--) {
		ancestor = *(struct dom_element **)wb_vector_at(&ancestors, index - 1U);
		error = page_cascaded_style(page, ancestor, &chain[0]);
		if (error != 0)
			break;
		args.element = ancestor;
		args.parent = &chain[0];
		args.count = index == ancestors.count ? 0 : 1;
		args.above = &chain[1];
		error = page_lend(page, transition_highlight_work, &args);
		if (error == 0)
			chain[1] = *style;
	}
	free(chain);
	wb_vector_release(&ancestors);
	return error;
}

/* Computes a highlight's style of one element (a work lent by transition_highlight_style). */
static int
transition_highlight_work(
	void *argument)
{
	struct transition_pseudo_args *args;
	int error;

	args = argument;
	error = css_engine_compute_highlight(args->page->css, args->element, args->pseudo, args->name, args->parent, args->count != 0 ? args->above : NULL, args->style);
	if (error != 0)
		return error;

	/* Succeeded: the style. */
	return 0;
}

/*
 * Computes the styles of a view transition's tree down to a pseudo-element, each level inheriting from the one
 * above it, into style[1] to style[count] (style[0] is the element's): a work lent by page_vt_pseudo_style.
 */
static int
transition_vt_work(
	void *argument)
{
	struct transition_pseudo_args *args;
	const struct vm_string *name;
	const struct vm_string *classes;
	int siblings;
	int level;
	int kind;
	int serial;
	int error;

	/* Each level, the root first; the root has no name nor classes, only the pseudo-element itself its siblings. */
	args = argument;
	error = 0;
	for (level = 0; error == 0 && level < args->count; level++) {
		kind = CSS_PSEUDO_ELEMENT_VT_ROOT + level;
		if (level == args->count - 1)
			kind = args->pseudo;
		name = args->name;
		classes = args->classes;
		if (kind == CSS_PSEUDO_ELEMENT_VT_ROOT) {
			name = NULL;
			classes = NULL;
		}
		siblings = CSS_VT_FIRST | CSS_VT_LAST;
		if (kind == args->pseudo)
			siblings = args->siblings;
		serial = kind == CSS_PSEUDO_ELEMENT_VT_ROOT && args->serial >= 0 ? 0 : args->serial;
		error = css_engine_compute_vt_pseudo(args->page->css, args->element, kind, name, classes, siblings, serial, &args->style[level], &args->style[level + 1]);
	}

	/* A script's animation of the pseudo-element has the last word, as in its box. */
	if (error == 0 && args->animated != NULL)
		error = css_engine_apply_text(args->page->css, &args->style[args->count], &args->style[args->count - 1], args->animated);
	if (error != 0)
		return error;

	/* Succeeded: the styles. */
	return 0;
}
