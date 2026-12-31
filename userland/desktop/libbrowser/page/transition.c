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

#include <errno.h>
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
	const struct css_style *parent;
	/* The highlight of the element above (transition_highlight_work, when count is nonzero). */
	const struct css_style *above;
	struct css_style *style;
};

static void transition_end(struct page *page);
static int transition_pseudo_work(void *argument);
static int transition_highlight_work(void *argument);
static int transition_highlight_style(struct page *page, struct dom_element *element, const struct vm_string *name, struct css_style *style);
static int transition_vt_work(void *argument);
static int transition_pseudo(struct page *page, struct dom_element *element, int pseudo, const struct css_style *parent, struct css_style *style);


/* Ends the transition: its snapshots are freed and the page is laid out without its tree. */
static void
transition_end(
	struct page *page)
{
	if (!page->transition_on)
		return;
	layout_transition_release(&page->transition);
	page->transition_on = 0;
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
	struct layout_transition_name *entry;
	const struct layout_box *box;
	size_t index;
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

		/* A page that shows nothing has no old state to capture. */
		if (page->layout.root != NULL)
			error = layout_transition_measure(&page->layout, &page->transition, 1);
		for (index = 0; error == 0 && index < page->transition.count; index++) {
			entry = &page->transition.names[index];
			box = NULL;
			if (!entry->is_root) {
				box = layout_transition_box(&page->transition, page->layout.root, entry->name, 0);
				if (box == NULL)
					continue;
			}
			error = paint_transition_capture(&page->layout, &page->transition, box, &entry->old_image);
		}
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
	if (error != 0) {
		transition_end(page);
		return 0;
	}
	page->transition.show = 1;
	page->transition.elapsed = 0.0f;
	page->transition_shown = page->now;
	page->transition.held = 0;
	page->transition_generation++;
	return 1;
}

/* The longest an animation of the transition's pseudo-elements runs below a box, in seconds (a paused or endless one never ends). */
double
page_transition_longest(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	struct css_animation animation;
	double longest;
	double length;
	int count;
	int index;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0.0;
	longest = 0.0;
	count = box->vt_tree && css_style_animates(box->style) ? css_animation_count(box->style) : 0;
	for (index = 0; index < count; index++) {
		css_animation_at(box->style, index, &animation);
		if (animation.name == NULL)
			continue;
		if (animation.paused || animation.iterations < 0.0f)
			length = 1.0e9;
		else
			length = (double)animation.duration * (double)animation.iterations + (animation.delay > 0 ? (double)animation.delay : 0.0);
		if (length > longest)
			longest = length;
	}
	for (child = box->first_child; child != NULL; child = child->next) {
		length = page_transition_longest(child, depth + 1);
		if (length > longest)
			longest = length;
	}
	return longest;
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

/* Sets how long the animations of the shown tree have run (a script setting the time of an animation), and has the page laid out again. */
void
page_view_transition_time(
	void *context,
	double milliseconds)
{
	struct page *page;

	page = context;
	if (!page->transition_on)
		return;
	page->transition.elapsed = (float)(milliseconds / 1000.0);
	page->transition.held = 1;
	page->transition_generation++;
}

/* Sets how long the animations of one pseudo-element of a name have run, and has the page laid out again. */
void
page_view_transition_time_of(
	void *context,
	double milliseconds,
	int pseudo,
	const struct vm_string *name)
{
	struct page *page;
	struct layout_transition_name *entry;

	page = context;
	if (!page->transition_on || pseudo < CSS_PSEUDO_ELEMENT_VT_GROUP || pseudo > CSS_PSEUDO_ELEMENT_VT_NEW)
		return;
	entry = layout_transition_find(&page->transition, name);
	if (entry == NULL)
		return;
	entry->elapsed[pseudo - CSS_PSEUDO_ELEMENT_VT_GROUP] = (float)(milliseconds / 1000.0);
	entry->elapsed_set[pseudo - CSS_PSEUDO_ELEMENT_VT_GROUP] = 1;
	page->transition_generation++;
}

/* Lists the names of the shown transition, one "name flags" line each (1: an old snapshot, 2: a new one). */
int
page_view_transition_names(
	void *context,
	struct wb_units *units)
{
	struct page *page;
	const struct layout_transition_name *entry;
	size_t index;
	size_t at;
	int error;

	page = context;
	if (!page->transition_on)
		return 0;
	for (index = 0; index < page->transition.count; index++) {
		entry = &page->transition.names[index];
		if (!entry->has_old && !entry->has_new)
			continue;
		for (at = 0; entry->name != NULL && at < entry->name->length; at++) {
			error = wb_units_append_code_point(units, vm_string_at(entry->name, at));
			if (error != 0)
				return error;
		}
		error = wb_units_append_code_point(units, ' ');
		if (error == 0)
			error = wb_units_append_code_point(units, (uint32_t)('0' + (entry->has_old ? 1 : 0) + (entry->has_new ? 2 : 0)));
		if (error == 0)
			error = wb_units_append_code_point(units, '\n');
		if (error != 0)
			return error;
	}
	return 0;
}

/* The seconds the animations of the shown tree run, from the boxes of the tree in the page's layout; -1 when the layout has none yet. */
static double
transition_shown_longest(
	const struct page *page)
{
	const struct layout_box *child;
	double longest;
	double length;
	int found;

	if (!page->laid_out || page->layout.root == NULL)
		return -1.0;
	longest = 0.0;
	found = 0;
	for (child = page->layout.root->first_child; child != NULL; child = child->next) {
		if (!child->vt_tree)
			continue;
		found = 1;
		length = page_transition_longest(child, 1);
		if (length > longest)
			longest = length;
	}
	return found ? longest : -1.0;
}

/* The milliseconds the animations of the shown tree run, as the last layout tells them (no layout is made); -1 when it does not tell them yet. */
double
page_view_transition_duration(
	void *context)
{
	struct page *page;
	double longest;

	page = context;
	if (!page->transition_on || !page->transition.show)
		return 0.0;
	longest = transition_shown_longest(page);
	return longest < 0.0 ? -1.0 : longest * 1000.0;
}

/*
 * Brings the animations of the shown tree to the page's time, as a frame's update of the animations does (a script that
 * set their time holds them, and they stay at their end once there); whether the tree is shown.
 */
int
page_view_transition_tick(
	struct page *page)
{
	double longest;
	float elapsed;

	if (!page->transition_on || !page->transition.show)
		return 0;
	if (page->transition.held)
		return 1;
	elapsed = (float)((page->now - page->transition_shown) / 1000.0);
	if (elapsed < 0.0f)
		elapsed = 0.0f;
	longest = transition_shown_longest(page);
	if (longest >= 0.0 && (double)elapsed > longest)
		elapsed = (float)longest;
	if (elapsed != page->transition.elapsed) {
		page->transition.elapsed = elapsed;
		page->transition_frame++;
	}
	return 1;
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
	size_t index;
	int moved;

	/* Only a tree that is shown, over a layout that stands. */
	if (!page->transition_on || !page->transition.show || !page->laid_out || page->layout.root == NULL)
		return 0;

	/* Each name of the new state but the root's, which is the viewport (one whose box is gone keeps the last it had). */
	moved = 0;
	for (index = 0; index < page->transition.count; index++) {
		entry = &page->transition.names[index];
		if (!entry->has_new || entry->new_is_root)
			continue;
		box = layout_transition_box(&page->transition, page->layout.root, entry->name, 0);
		if (box != NULL && box->fragmented && !page->transition_broken && page->window != NULL) {
			page->transition_broken = 1;
			bind_window_view_transition_break(page->window, 1);
		}
		if (box == NULL || box->fragmented || !layout_transition_view_rect(&page->layout, box, &rect))
			continue;
		if (rect.x == entry->new_rect.x && rect.y == entry->new_rect.y &&
		    rect.width == entry->new_rect.width && rect.height == entry->new_rect.height)
			continue;
		entry->new_rect = rect;
		moved = 1;
	}

	/* Only the boxes of the tree read the rectangles: the others may be taken from this layout, as when the time moves. */
	if (moved)
		page->transition_frame++;
	return moved;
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
	static const char prefix[] = "-ua-view-transition-group-anim-";
	const char *given;
	uint16_t units[160];
	size_t used;
	size_t at;
	const struct vm_string *classes;
	size_t first;
	size_t last;
	size_t index;
	uint32_t lookups;
	uint32_t met;
	int siblings;
	int count;
	int changed;
	int theirs;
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
	if (pseudo == CSS_PSEUDO_ELEMENT_HIGHLIGHT || pseudo == CSS_PSEUDO_ELEMENT_SELECTION)
		return transition_highlight_style(page, element, name, style);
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
	/* The levels of the tree down to the pseudo-element, on the style thread. */
	if (error == 0) {
		args.page = page;
		args.element = element;
		args.pseudo = pseudo;
		args.name = name;
		args.classes = classes;
		args.siblings = siblings;
		args.count = count;
		args.parent = NULL;
		args.style = chain;
		error = page_lend(page, transition_vt_work, &args);
	}
	if (error == 0)
		*style = chain[count];

	/*
	 * The UA's isolation is for a name with both snapshots, and its images blend as plus-lighter while the UA's
	 * own animation of them runs (an author's animation-name takes the blending away with it).
	 */
	if (error == 0 && page->transition_on && pseudo >= CSS_PSEUDO_ELEMENT_VT_GROUP && pseudo <= CSS_PSEUDO_ELEMENT_VT_NEW) {
		entry = layout_transition_find(&page->transition, name);
		if (entry != NULL && !(entry->has_old && entry->has_new) && pseudo == CSS_PSEUDO_ELEMENT_VT_PAIR)
			style->isolation = 0;
		if (entry != NULL && entry->has_old && entry->has_new && style->animation_name != NULL && style->mix_blend_mode == 0 &&
		    ((pseudo == CSS_PSEUDO_ELEMENT_VT_OLD && vm_string_equal_ascii(style->animation_name, "-ua-view-transition-fade-out")) ||
		     (pseudo == CSS_PSEUDO_ELEMENT_VT_NEW && vm_string_equal_ascii(style->animation_name, "-ua-view-transition-fade-in"))))
			style->mix_blend_mode = 1;
	}

	/*
	 * The UA's animations by the snapshots a name has: the group moves only between two, an image fades by its state, and a
	 * group's mix-blend-mode needs both.  An author's animation-name stands as it is.
	 */
	theirs = 0;
	if (error == 0 && style->animation_name != NULL)
		theirs = vm_string_equal_ascii(style->animation_name, "-ua-view-transition-group") ||
		    vm_string_equal_ascii(style->animation_name, "-ua-view-transition-fade-out") ||
		    vm_string_equal_ascii(style->animation_name, "-ua-view-transition-fade-in");
	if (theirs && page->transition_on && pseudo >= CSS_PSEUDO_ELEMENT_VT_GROUP && pseudo <= CSS_PSEUDO_ELEMENT_VT_NEW) {
		entry = layout_transition_find(&page->transition, name);
		if (entry != NULL) {
			given = NULL;
			used = 0;
			if (pseudo == CSS_PSEUDO_ELEMENT_VT_GROUP) {
				if (entry->has_old && entry->has_new) {
					for (at = 0; prefix[at] != '\0'; at++)
						units[used++] = (uint16_t)(unsigned char)prefix[at];
					for (at = 0; entry->name != NULL && at < entry->name->length && used < 160U; at++)
						units[used++] = vm_string_at(entry->name, at);
				}
			} else if (pseudo == CSS_PSEUDO_ELEMENT_VT_OLD) {
				if (entry->has_old)
					given = entry->has_new ? "-ua-view-transition-fade-out, -ua-mix-blend-mode-plus-lighter" : "-ua-view-transition-fade-out";
			} else if (pseudo == CSS_PSEUDO_ELEMENT_VT_NEW) {
				if (entry->has_new)
					given = entry->has_old ? "-ua-view-transition-fade-in, -ua-mix-blend-mode-plus-lighter" : "-ua-view-transition-fade-in";
			}
			for (at = 0; given != NULL && given[at] != '\0' && used < 160U; at++)
				units[used++] = (uint16_t)(unsigned char)given[at];
			if (used == 0) {
				style->animation_name = NULL;
				style->animation_more = NULL;
			} else if (pseudo != CSS_PSEUDO_ELEMENT_VT_PAIR) {
				style->animation_name = vm_atom_from_units(page->heap, units, used);
				style->animation_more = NULL;
			}
		}
	}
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
	error = css_engine_compute_highlight(args->page->css, args->element, args->name, args->parent, args->count != 0 ? args->above : NULL, args->style);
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
		error = css_engine_compute_vt_pseudo(args->page->css, args->element, kind, name, classes, siblings, -1.0f, &args->style[level], &args->style[level + 1]);
	}
	if (error != 0)
		return error;

	/* Succeeded: the styles. */
	return 0;
}
