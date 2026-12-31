/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The values of the scroll timelines: animation-timeline and
 * animation-range, the names an element gives its timelines
 * (scroll-timeline, view-timeline and timeline-scope), and the texts of
 * these as computed and declared values show them.
 *
 * A declared value is a list of entries (struct css_timeline_list); the
 * cascade turns it into the computed form (css.h).  The properties are
 * known only while BROWSER_SCROLL_TIMELINE=on.
 * https://drafts.csswg.org/scroll-animations-1/
 */

#include "css/internal.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* A property this file reads: its name and number, or (shorthand 1) its css_timeline_shorthand. */
struct timeline_name {
	const char *name;
	int property;
	int shorthand;
};

static const struct timeline_name timeline_names[] = {
	{ "animation-timeline", CSS_PROP_ANIMATION_TIMELINE, 0 },
	{ "animation-range-start", CSS_PROP_ANIMATION_RANGE_START, 0 },
	{ "animation-range-end", CSS_PROP_ANIMATION_RANGE_END, 0 },
	{ "scroll-timeline-name", CSS_PROP_SCROLL_TIMELINE_NAME, 0 },
	{ "scroll-timeline-axis", CSS_PROP_SCROLL_TIMELINE_AXIS, 0 },
	{ "view-timeline-name", CSS_PROP_VIEW_TIMELINE_NAME, 0 },
	{ "view-timeline-axis", CSS_PROP_VIEW_TIMELINE_AXIS, 0 },
	{ "view-timeline-inset", CSS_PROP_VIEW_TIMELINE_INSET, 0 },
	{ "timeline-scope", CSS_PROP_TIMELINE_SCOPE, 0 },
	{ "scroll-timeline", CSS_TIMELINE_SHORT_SCROLL, 1 },
	{ "view-timeline", CSS_TIMELINE_SHORT_VIEW, 1 },
	{ "animation-range", CSS_TIMELINE_SHORT_RANGE, 1 },
	{ NULL, 0, 0 }
};

/* The longhands of each shorthand, in the order of the value's parts. */
static const int timeline_longhands[3][CSS_TIMELINE_SHORT_MOST] = {
	{ CSS_PROP_SCROLL_TIMELINE_NAME, CSS_PROP_SCROLL_TIMELINE_AXIS, 0 },
	{ CSS_PROP_VIEW_TIMELINE_NAME, CSS_PROP_VIEW_TIMELINE_AXIS, CSS_PROP_VIEW_TIMELINE_INSET },
	{ CSS_PROP_ANIMATION_RANGE_START, CSS_PROP_ANIMATION_RANGE_END, 0 }
};
static const unsigned timeline_longhand_count[3] = { 2U, 3U, 2U };

/* The words of the axes, of the scrollers and of the range edges, by their numbers. */
static const char *const timeline_axes[] = { "block", "inline", "x", "y" };
static const char *const timeline_scrollers[] = { "nearest", "root", "self" };
static const char *const timeline_ranges[] = {
	"normal", "", "cover", "contain", "entry", "exit", "entry-crossing", "exit-crossing", "scroll"
};

static const uint16_t timeline_auto_units[4] = { 'a', 'u', 't', 'o' };

static int timeline_word(const struct css_token *token, const char *const *words, int count);
static size_t timeline_space(const struct css_token *tokens, size_t count, size_t at);
static size_t timeline_component(const struct css_token *tokens, size_t count, size_t at);
static int timeline_dashed(struct css_parse *parse, const struct css_token *token, const struct vm_string **name);
static int timeline_length(struct css_parse *parse, const struct css_token *tokens, size_t count, size_t *at, struct css_timeline_item *item, int slot);
static int timeline_inset(struct css_parse *parse, const struct css_token *tokens, size_t count, size_t *at, struct css_timeline_item *item);
static int timeline_edge(struct css_parse *parse, const struct css_token *tokens, size_t count, size_t *at, struct css_timeline_item *item);
static int timeline_scroll(const struct css_token *tokens, size_t count, struct css_timeline_item *item);
static int timeline_view(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_timeline_item *item);
static int timeline_use(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_timeline_item *item);
static int timeline_item(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_timeline_item *item);
static int timeline_named(struct css_parse *parse, int shorthand, const struct css_token *tokens, size_t count, struct css_timeline_item *items);
static int timeline_next(const struct css_token *tokens, size_t count, size_t *at, size_t *from, size_t *length);
static void timeline_add(struct css_timeline_list *list, const struct css_timeline_item *item);
static int timeline_ascii(const char *text, struct wb_units *out);
static struct css_timeline_text timeline_declared_text(const struct css_timeline_item *item, int slot, const uint16_t *source);
static int timeline_text_is(const struct css_timeline_text *text, const char *ascii);
static int timeline_write_item(int property, const struct css_timeline_item *item, const uint16_t *source, struct wb_units *out);
static int timeline_write_longhand(int property, const struct css_timeline_list *list, const uint16_t *source, struct wb_units *out);
static int timeline_write_shorthand(int shorthand, const struct css_timeline_list *const *lists, const uint16_t *const *sources, struct wb_units *out);
static int timeline_tokens(struct wb_arena *arena, const uint16_t *units, size_t length, struct css_token **tokens, size_t *count, size_t *first);

/*
 * Tells whether the scroll timeline properties are known.
 */
int
css_timelines_enabled(
	void)
{
	static int asked = -1;
	const char *value;
	int made;

	/* Read once (a race writes the same value). */
	made = portable_atomic_load(&asked, PORTABLE_RELAXED);
	if (made >= 0)
		return made;
	made = 0;
	value = getenv("BROWSER_SCROLL_TIMELINE");
	if (value != NULL && strcmp(value, "on") == 0)
		made = 1;
	portable_atomic_store(&asked, made, PORTABLE_RELAXED);
	return made;
}

/*
 * Gives the part of a timeline that a range name covers: from and to are the
 * scroll, counted from the start of the writing direction, in CSS pixels.
 *
 * A name is a part of the way a view timeline's subject goes across what is
 * seen; a plain offset and normal take the whole way (cover), and scroll
 * takes all the scroller scrolls over.  A scroll() timeline has no subject:
 * every name is the whole of it.  Returns 0 when the timeline has no extent.
 * https://drafts.csswg.org/scroll-animations-1/#view-timelines-ranges
 */
int
css_timeline_range(
	const struct css_timeline_state *state,
	int name,
	double *from,
	double *to)
{
	double entry_start;
	double entry_end;
	double exit_start;
	double exit_end;

	/* A scroll() timeline is as long as its scroller scrolls. */
	if (!state->view) {
		*from = 0.0;
		*to = fabs(state->range);
		return *to > 0.0 ? 1 : 0;
	}

	/* The four places of the subject: entering (E0, E1) and leaving (X0, X1). */
	entry_start = state->edge[0];
	entry_end = state->edge[1];
	exit_start = state->edge[2];
	exit_end = state->edge[3];
	switch (name) {
	case CSS_RANGE_CONTAIN:
		*from = fmin(entry_end, exit_start);
		*to = fmax(entry_end, exit_start);
		break;
	case CSS_RANGE_ENTRY:
		*from = entry_start;
		*to = fmin(entry_end, exit_start);
		break;
	case CSS_RANGE_EXIT:
		*from = fmax(entry_end, exit_start);
		*to = exit_end;
		break;
	case CSS_RANGE_ENTRY_CROSSING:
		*from = entry_start;
		*to = entry_end;
		break;
	case CSS_RANGE_EXIT_CROSSING:
		*from = exit_start;
		*to = exit_end;
		break;
	case CSS_RANGE_SCROLL:
		*from = 0.0;
		*to = state->scroll_length;
		break;
	default:
		*from = entry_start;
		*to = exit_end;
		break;
	}

	/* The timeline is the whole way from entering to leaving. */
	return exit_end - entry_start > 0.0 ? 1 : 0;
}

/*
 * Gives where an edge of animation-range is on a timeline, in percent of it
 * (below 0 and above 100 too); a percentage of an offset is of the part its
 * name covers, and normal is the timeline's start, or its end for end.
 */
double
css_timeline_edge(
	const struct css_timeline_state *state,
	const struct css_range_edge *edge,
	int end)
{
	double initial;
	double zoom;
	double low;
	double high;
	double from;
	double to;
	double offset;
	int extent;

	/* normal, and a timeline with nothing to measure an offset on. */
	initial = end ? 100.0 : 0.0;
	if (edge == NULL || edge->name == CSS_RANGE_NORMAL)
		return initial;
	extent = css_timeline_range(state, CSS_RANGE_PLAIN, &low, &high);
	if (!extent)
		return initial;

	/* The offset from the start of the named part, its lengths in the layout's pixels. */
	(void)css_timeline_range(state, edge->name, &from, &to);
	zoom = state->zoom > 0.0 ? state->zoom : 1.0;
	offset = (double)css_length_at(&edge->offset, (float)((to - from) * zoom)) / zoom;
	return (from + offset - low) / (high - low) * 100.0;
}

/*
 * Reads a text that is one edge of animation-range, as a script writes it:
 * *name is the range's number (CSS_RANGE_NORMAL, CSS_RANGE_PLAIN for an
 * offset alone ...) and units[*from .. *to] the offset as it was written (both
 * 0 without one).  Returns EINVAL for another text, or ENOMEM.
 */
int
css_timeline_range_text(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	int *name,
	size_t *from,
	size_t *to)
{
	const struct css_timeline_item *item;
	struct css_token *tokens;
	struct css_parse parse;
	struct wb_arena arena;
	struct css_value value;
	size_t first;
	size_t count;
	int error;

	/* One entry of the longhand (the start's: both edges read the same texts). */
	wb_arena_init(&arena, 0U);
	error = timeline_tokens(&arena, units, length, &tokens, &count, &first);
	if (error != 0)
		goto cleanup;
	memset(&parse, 0, sizeof(parse));
	parse.heap = heap;
	parse.arena = &arena;
	error = css_timeline_parse(&parse, CSS_PROP_ANIMATION_RANGE_START, tokens + first, count, &value);
	if (error != 0)
		goto cleanup;
	if (value.timeline->total != 1U) {
		error = EINVAL;
		goto cleanup;
	}
	item = &value.timeline->items[0];
	*name = item->kind;
	*from = item->from[0];
	*to = item->to[0];

cleanup:
	wb_arena_release(&arena);
	return error;
}

/*
 * Parses a longhand of the scroll timelines into a list of the parse's arena.
 * Returns EINVAL for another value, or ENOMEM.
 */
int
css_timeline_parse(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_timeline_list *list;
	struct css_timeline_item item;
	size_t at;
	size_t from;
	size_t length;
	int more;
	int error;

	/* The list. */
	list = wb_arena_alloc(parse->arena, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	memset(list, 0, sizeof(*list));
	value->kind = CSS_VALUE_TIMELINE;
	value->timeline = list;

	/* timeline-scope's words stand alone: none is the initial value. */
	if (property == CSS_PROP_TIMELINE_SCOPE && count == 1U && tokens[0].type == CSS_TOKEN_IDENT) {
		if (css_ident_equal(&tokens[0], "none"))
			return 0;
		if (css_ident_equal(&tokens[0], "all")) {
			list->all = 1U;
			return 0;
		}
	}

	/* An entry for each part between the commas. */
	at = 0;
	more = 1;
	while (more) {
		more = timeline_next(tokens, count, &at, &from, &length);
		memset(&item, 0, sizeof(item));
		error = timeline_item(parse, property, tokens + from, length, &item);
		if (error != 0)
			return error;
		timeline_add(list, &item);
	}

	/* Succeeded: the list is parsed. */
	return 0;
}

/*
 * Parses a shorthand of the scroll timelines into a value for each longhand
 * (values and properties hold CSS_TIMELINE_SHORT_MOST; *made says how
 * many).  Returns EINVAL for another value, or ENOMEM.
 */
int
css_timeline_shorthand_parse(
	struct css_parse *parse,
	int shorthand,
	const struct css_token *tokens,
	size_t count,
	int *properties,
	struct css_value *values,
	size_t *made)
{
	struct css_timeline_list *lists[CSS_TIMELINE_SHORT_MOST];
	struct css_timeline_item items[CSS_TIMELINE_SHORT_MOST];
	size_t at;
	size_t from;
	size_t length;
	unsigned part;
	unsigned parts;
	int more;
	int error;

	/* A list for each longhand. */
	parts = timeline_longhand_count[shorthand];
	for (part = 0; part < parts; part++) {
		lists[part] = wb_arena_alloc(parse->arena, sizeof(*lists[part]));
		if (lists[part] == NULL)
			return ENOMEM;
		memset(lists[part], 0, sizeof(*lists[part]));
	}

	/* Each part between the commas gives every longhand an entry. */
	at = 0;
	more = 1;
	while (more) {
		more = timeline_next(tokens, count, &at, &from, &length);
		memset(items, 0, sizeof(items));
		error = timeline_named(parse, shorthand, tokens + from, length, items);
		if (error != 0)
			return error;
		for (part = 0; part < parts; part++)
			timeline_add(lists[part], &items[part]);
	}

	/* The values. */
	memset(values, 0, parts * sizeof(*values));
	for (part = 0; part < parts; part++) {
		properties[part] = timeline_longhands[shorthand][part];
		values[part].kind = CSS_VALUE_TIMELINE;
		values[part].timeline = lists[part];
	}
	*made = parts;

	/* Succeeded: the longhands' lists are parsed. */
	return 0;
}

/*
 * Writes one entry of animation-timeline; insets (two texts) are view()'s.
 */
int
css_timeline_write_use(
	int kind,
	int scroller,
	int axis,
	const struct vm_string *name,
	const struct css_timeline_text *insets,
	struct wb_units *out)
{
	int automatic;
	int error;

	/* The words and the name. */
	if (kind == CSS_TIMELINE_AUTO)
		return timeline_ascii("auto", out);
	if (kind == CSS_TIMELINE_NONE)
		return timeline_ascii("none", out);
	if (kind == CSS_TIMELINE_NAME)
		return css_serialize_ident(name, out);

	/* scroll(): the scroller unless it is nearest, then the axis unless it is block. */
	if (kind == CSS_TIMELINE_SCROLL) {
		error = timeline_ascii("scroll(", out);
		if (error == 0 && scroller != CSS_TIMELINE_NEAREST)
			error = timeline_ascii(timeline_scrollers[scroller], out);
		if (error == 0 && scroller != CSS_TIMELINE_NEAREST && axis != CSS_TIMELINE_BLOCK)
			error = timeline_ascii(" ", out);
		if (error == 0 && axis != CSS_TIMELINE_BLOCK)
			error = timeline_ascii(timeline_axes[axis], out);
		if (error == 0)
			error = timeline_ascii(")", out);
		return error;
	}

	/* view(): the axis unless it is block, then the insets unless both are auto. */
	automatic = timeline_text_is(&insets[0], "auto") && timeline_text_is(&insets[1], "auto");
	error = timeline_ascii("view(", out);
	if (error == 0 && axis != CSS_TIMELINE_BLOCK)
		error = timeline_ascii(timeline_axes[axis], out);
	if (error == 0 && axis != CSS_TIMELINE_BLOCK && !automatic)
		error = timeline_ascii(" ", out);
	if (error == 0 && !automatic)
		error = css_timeline_write_inset(insets, out);
	if (error == 0)
		error = timeline_ascii(")", out);
	return error;
}

/*
 * Writes one entry of a range edge (start nonzero for animation-range-start);
 * a named edge leaves out the offset it has without one.
 */
int
css_timeline_write_edge(
	int name,
	const struct css_timeline_text *offset,
	int start,
	struct wb_units *out)
{
	int error;

	/* normal, and an offset alone. */
	if (name == CSS_RANGE_NORMAL)
		return timeline_ascii("normal", out);
	if (name == CSS_RANGE_PLAIN)
		return wb_units_append(out, offset->units, offset->length);

	/* A name, and its offset unless it is the whole range's end of that side. */
	error = timeline_ascii(timeline_ranges[name], out);
	if (error != 0 || offset->length == 0U || timeline_text_is(offset, start ? "0%" : "100%"))
		return error;
	error = timeline_ascii(" ", out);
	if (error != 0)
		return error;
	return wb_units_append(out, offset->units, offset->length);
}

/*
 * Writes one entry of view-timeline-inset: one text when the two are alike.
 */
int
css_timeline_write_inset(
	const struct css_timeline_text *insets,
	struct wb_units *out)
{
	int error;

	/* The start's. */
	error = wb_units_append(out, insets[0].units, insets[0].length);
	if (error != 0)
		return error;

	/* The end's when it differs. */
	if (insets[0].length == insets[1].length && memcmp(insets[0].units, insets[1].units, insets[0].length * sizeof(uint16_t)) == 0)
		return 0;
	error = timeline_ascii(" ", out);
	if (error != 0)
		return error;
	return wb_units_append(out, insets[1].units, insets[1].length);
}

/*
 * Writes an axis of a scroll or view timeline.
 */
int
css_timeline_write_axis(
	int axis,
	struct wb_units *out)
{
	/* The word. */
	return timeline_ascii(timeline_axes[axis], out);
}

/*
 * Writes a declared value of a timeline property in its canonical form into
 * out.  *handled is 0 for another property, a value this does not read (a
 * CSS-wide keyword is one), or a list longer than the one kept.  Returns 0
 * or ENOMEM.
 */
int
css_timeline_canonical(
	struct vm_heap *heap,
	const struct vm_string *name,
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	const struct timeline_name *row;
	const struct css_timeline_list *lists[CSS_TIMELINE_SHORT_MOST];
	const uint16_t *sources[CSS_TIMELINE_SHORT_MOST];
	struct css_value values[CSS_TIMELINE_SHORT_MOST];
	int properties[CSS_TIMELINE_SHORT_MOST];
	struct css_parse parse;
	struct css_token *tokens;
	struct wb_units text;
	struct wb_arena arena;
	size_t count;
	size_t first;
	size_t made;
	size_t at;
	int error;

	/* One of the properties, while they are known. */
	*handled = 0;
	if (!css_timelines_enabled())
		return 0;
	for (row = timeline_names; row->name != NULL; row++) {
		if (vm_string_equal_ascii(name, row->name))
			break;
	}
	if (row->name == NULL)
		return 0;

	/* The value's tokens. */
	wb_units_init(&text);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &text);
	if (error == 0)
		error = timeline_tokens(&arena, text.data, text.length, &tokens, &count, &first);
	if (error != 0 || count == 0U)
		goto cleanup;
	parse.heap = heap;
	parse.arena = &arena;
	parse.quirks = 0;

	/* The lists the value declares. */
	made = 1U;
	memset(values, 0, sizeof(values));
	if (row->shorthand)
		error = css_timeline_shorthand_parse(&parse, row->property, tokens + first, count, properties, values, &made);
	else
		error = css_timeline_parse(&parse, row->property, tokens + first, count, &values[0]);
	if (error != 0) {
		if (error == EINVAL)
			error = 0;
		goto cleanup;
	}
	for (at = 0; at < made; at++) {
		lists[at] = values[at].timeline;
		sources[at] = text.data;
		if (lists[at]->total > CSS_ANIMATIONS)
			goto cleanup;
	}

	/* Their canonical text. */
	if (row->shorthand)
		error = timeline_write_shorthand(row->property, lists, sources, out);
	else
		error = timeline_write_longhand(row->property, lists[0], text.data, out);
	*handled = error == 0;

cleanup:
	wb_arena_release(&arena);
	wb_units_release(&text);
	return error;
}

/*
 * Appends the value a longhand takes of a timeline shorthand's value; *found
 * is 0 when the value is not read or the shorthand has no such longhand.
 */
int
css_timeline_shorthand_part(
	struct vm_heap *heap,
	const struct vm_string *shorthand,
	const struct vm_string *value,
	const char *longhand,
	struct wb_units *out,
	int *found)
{
	const struct timeline_name *row;
	const struct timeline_name *part;
	struct css_value values[CSS_TIMELINE_SHORT_MOST];
	int properties[CSS_TIMELINE_SHORT_MOST];
	struct css_parse parse;
	struct css_token *tokens;
	struct wb_units text;
	struct wb_arena arena;
	size_t count;
	size_t first;
	size_t made;
	size_t at;
	int error;

	/* The shorthand and the longhand. */
	*found = 0;
	if (!css_timelines_enabled())
		return 0;
	for (row = timeline_names; row->name != NULL; row++) {
		if (row->shorthand && vm_string_equal_ascii(shorthand, row->name))
			break;
	}
	for (part = timeline_names; part->name != NULL; part++) {
		if (!part->shorthand && strcmp(longhand, part->name) == 0)
			break;
	}
	if (row->name == NULL || part->name == NULL)
		return 0;

	/* The value's tokens and lists. */
	wb_units_init(&text);
	wb_arena_init(&arena, 0);
	made = 0;
	error = vm_string_append_units(value, &text);
	if (error == 0)
		error = timeline_tokens(&arena, text.data, text.length, &tokens, &count, &first);
	if (error != 0 || count == 0U)
		goto cleanup;
	parse.heap = heap;
	parse.arena = &arena;
	parse.quirks = 0;
	error = css_timeline_shorthand_parse(&parse, row->property, tokens + first, count, properties, values, &made);
	if (error != 0) {
		if (error == EINVAL)
			error = 0;
		goto cleanup;
	}

	/* The longhand's list, written. */
	for (at = 0; at < made; at++) {
		if (properties[at] != part->property || values[at].timeline->total > CSS_ANIMATIONS)
			continue;
		error = timeline_write_longhand(part->property, values[at].timeline, text.data, out);
		*found = error == 0;
	}

cleanup:
	wb_arena_release(&arena);
	wb_units_release(&text);
	return error;
}

/*
 * Appends a timeline shorthand's value made of its longhands' values (in the
 * order of the parts of the shorthand); *found is 0 when the lists cannot be
 * written as one (they differ in length).
 */
int
css_timeline_join(
	struct vm_heap *heap,
	const char *shorthand,
	const struct css_timeline_text *values,
	unsigned count,
	struct wb_units *out,
	int *found)
{
	const struct timeline_name *row;
	const struct css_timeline_list *lists[CSS_TIMELINE_SHORT_MOST];
	const uint16_t *sources[CSS_TIMELINE_SHORT_MOST];
	struct css_value parsed;
	struct css_parse parse;
	struct css_token *tokens;
	struct wb_arena arena;
	size_t tokens_count;
	size_t first;
	unsigned at;
	int error;

	/* The shorthand. */
	*found = 0;
	if (!css_timelines_enabled())
		return 0;
	for (row = timeline_names; row->name != NULL; row++) {
		if (row->shorthand && strcmp(shorthand, row->name) == 0)
			break;
	}
	if (row->name == NULL || count != timeline_longhand_count[row->property])
		return 0;

	/* Each longhand's list. */
	wb_arena_init(&arena, 0);
	parse.heap = heap;
	parse.arena = &arena;
	parse.quirks = 0;
	error = 0;
	for (at = 0; at < count; at++) {
		error = timeline_tokens(&arena, values[at].units, values[at].length, &tokens, &tokens_count, &first);
		if (error != 0 || tokens_count == 0U)
			goto cleanup;
		memset(&parsed, 0, sizeof(parsed));
		error = css_timeline_parse(&parse, timeline_longhands[row->property][at], tokens + first, tokens_count, &parsed);
		if (error != 0) {
			if (error == EINVAL)
				error = 0;
			goto cleanup;
		}
		lists[at] = parsed.timeline;
		sources[at] = values[at].units;

		/* The lists are one only when they are as long as each other. */
		if (lists[at]->total > CSS_ANIMATIONS || lists[at]->total != lists[0]->total)
			goto cleanup;
	}

	/* The shorthand's text. */
	error = timeline_write_shorthand(row->property, lists, sources, out);
	*found = error == 0;

cleanup:
	wb_arena_release(&arena);
	return error;
}

/* Tells which of a list of words an identifier is (-1 for none; an empty word is never one). */
static int
timeline_word(
	const struct css_token *token,
	const char *const *words,
	int count)
{
	int index;

	/* Only an identifier. */
	if (token->type != CSS_TOKEN_IDENT)
		return -1;
	for (index = 0; index < count; index++) {
		if (words[index][0] != '\0' && css_ident_equal(token, words[index]))
			return index;
	}

	/* It is none of them. */
	return -1;
}

/* The place of the next token that is not whitespace from at. */
static size_t
timeline_space(
	const struct css_token *tokens,
	size_t count,
	size_t at)
{
	/* Past the spaces. */
	while (at < count && tokens[at].type == CSS_TOKEN_WHITESPACE)
		at++;
	return at;
}

/* The place after the component at at: a token, or a function or a block with what it holds. */
static size_t
timeline_component(
	const struct css_token *tokens,
	size_t count,
	size_t at)
{
	int depth;
	int type;

	/* A plain token. */
	type = tokens[at].type;
	at++;
	if (type != CSS_TOKEN_FUNCTION && type != CSS_TOKEN_OPEN_PAREN && type != CSS_TOKEN_OPEN_SQUARE && type != CSS_TOKEN_OPEN_CURLY)
		return at;

	/* Up to the close that answers it (the end of the value closes what is open). */
	depth = 1;
	while (at < count && depth > 0) {
		type = tokens[at].type;
		if (type == CSS_TOKEN_FUNCTION || type == CSS_TOKEN_OPEN_PAREN || type == CSS_TOKEN_OPEN_SQUARE || type == CSS_TOKEN_OPEN_CURLY)
			depth++;
		else if (type == CSS_TOKEN_CLOSE_PAREN || type == CSS_TOKEN_CLOSE_SQUARE || type == CSS_TOKEN_CLOSE_CURLY)
			depth--;
		at++;
	}
	return at;
}

/* Reads a dashed identifier as an atom. */
static int
timeline_dashed(
	struct css_parse *parse,
	const struct css_token *token,
	const struct vm_string **name)
{
	/* An identifier that starts with two hyphens. */
	if (token->type != CSS_TOKEN_IDENT || token->length <= 2U || token->text[0] != '-' || token->text[1] != '-')
		return EINVAL;
	*name = css_atom_from_units(parse->heap, token->text, token->length);
	if (*name == NULL)
		return ENOMEM;

	/* Succeeded: the name. */
	return 0;
}

/* Reads auto, a length or a percentage at *at into a slot of an entry; *at moves past it. */
static int
timeline_length(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	size_t *at,
	struct css_timeline_item *item,
	int slot)
{
	size_t end;
	int error;

	/* The component. */
	if (*at >= count)
		return EINVAL;
	end = timeline_component(tokens, count, *at);

	/* auto is a keyword of the unit auto. */
	if (tokens[*at].type == CSS_TOKEN_IDENT) {
		if (!css_ident_equal(&tokens[*at], "auto"))
			return EINVAL;
		memset(&item->length[slot], 0, sizeof(item->length[slot]));
		item->length[slot].kind = CSS_VALUE_KEYWORD;
		item->length[slot].keyword = CSS_UNIT_AUTO;
	} else {
		error = css_parse_length_component(parse, tokens + *at, end - *at, &item->length[slot]);
		if (error != 0)
			return error;
	}

	/* The text it was written as. */
	item->from[slot] = tokens[*at].source_start;
	item->to[slot] = tokens[end - 1U].source_end;
	*at = end;

	/* Succeeded: the length. */
	return 0;
}

/* Reads one or two insets at *at; one stands for both. */
static int
timeline_inset(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	size_t *at,
	struct css_timeline_item *item)
{
	size_t next;
	int word;
	int error;

	/* The first. */
	error = timeline_length(parse, tokens, count, at, item, 0);
	if (error != 0)
		return error;

	/* A second, unless what follows is nothing or an axis. */
	next = timeline_space(tokens, count, *at);
	word = next < count ? timeline_word(&tokens[next], timeline_axes, 4) : -1;
	if (next >= count || word >= 0) {
		item->length[1] = item->length[0];
		item->from[1] = item->from[0];
		item->to[1] = item->to[0];
		return 0;
	}
	*at = next;
	error = timeline_length(parse, tokens, count, at, item, 1);
	if (error != 0)
		return error;

	/* Succeeded: both. */
	return 0;
}

/* Reads one edge of a range at *at: normal, an offset, or a range name with an offset or without. */
static int
timeline_edge(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	size_t *at,
	struct css_timeline_item *item)
{
	size_t next;
	int name;
	int error;

	/* normal or a name. */
	if (*at >= count)
		return EINVAL;
	if (tokens[*at].type == CSS_TOKEN_IDENT) {
		name = timeline_word(&tokens[*at], timeline_ranges, 9);
		if (name < 0)
			return EINVAL;
		item->kind = (unsigned char)name;
		(*at)++;
		if (name == CSS_RANGE_NORMAL)
			return 0;

		/* An offset after it, unless what follows is another edge. */
		next = timeline_space(tokens, count, *at);
		if (next >= count || tokens[next].type == CSS_TOKEN_IDENT)
			return 0;
		*at = next;
	} else {
		item->kind = CSS_RANGE_PLAIN;
	}

	/* The offset. */
	error = timeline_length(parse, tokens, count, at, item, 0);
	if (error != 0)
		return error;

	/* Succeeded: the edge. */
	return 0;
}

/* Reads the arguments of scroll(): a scroller and an axis, each at most once, in any order. */
static int
timeline_scroll(
	const struct css_token *tokens,
	size_t count,
	struct css_timeline_item *item)
{
	size_t at;
	int scroller;
	int axis;
	int have_scroller;
	int have_axis;

	/* Each word. */
	item->kind = CSS_TIMELINE_SCROLL;
	have_scroller = 0;
	have_axis = 0;
	for (at = timeline_space(tokens, count, 0); at < count; at = timeline_space(tokens, count, at + 1U)) {
		scroller = timeline_word(&tokens[at], timeline_scrollers, 3);
		axis = timeline_word(&tokens[at], timeline_axes, 4);
		if (scroller >= 0 && !have_scroller) {
			item->scroller = (unsigned char)scroller;
			have_scroller = 1;
		} else if (axis >= 0 && !have_axis) {
			item->axis = (unsigned char)axis;
			have_axis = 1;
		} else {
			return EINVAL;
		}
	}

	/* Succeeded: scroll(). */
	return 0;
}

/* Reads the arguments of view(): an axis and insets, each at most once, in any order. */
static int
timeline_view(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_timeline_item *item)
{
	size_t at;
	int axis;
	int have_axis;
	int have_inset;
	int error;
	int slot;

	/* Both insets are auto unless written. */
	item->kind = CSS_TIMELINE_VIEW;
	for (slot = 0; slot < 2; slot++) {
		item->length[slot].kind = CSS_VALUE_KEYWORD;
		item->length[slot].keyword = CSS_UNIT_AUTO;
	}

	/* The parts. */
	have_axis = 0;
	have_inset = 0;
	at = timeline_space(tokens, count, 0);
	while (at < count) {
		axis = timeline_word(&tokens[at], timeline_axes, 4);
		if (axis >= 0 && !have_axis) {
			item->axis = (unsigned char)axis;
			have_axis = 1;
			at++;
		} else if (!have_inset) {
			error = timeline_inset(parse, tokens, count, &at, item);
			if (error != 0)
				return error;
			have_inset = 1;
		} else {
			return EINVAL;
		}
		at = timeline_space(tokens, count, at);
	}

	/* Succeeded: view(). */
	return 0;
}

/* Reads one entry of animation-timeline: auto, none, a name, scroll() or view(). */
static int
timeline_use(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_timeline_item *item)
{
	size_t inside;
	int error;

	/* A word or a name. */
	if (tokens[0].type == CSS_TOKEN_IDENT) {
		if (count != 1U)
			return EINVAL;
		if (css_ident_equal(&tokens[0], "auto")) {
			item->kind = CSS_TIMELINE_AUTO;
			return 0;
		}
		if (css_ident_equal(&tokens[0], "none")) {
			item->kind = CSS_TIMELINE_NONE;
			return 0;
		}
		item->kind = CSS_TIMELINE_NAME;
		error = timeline_dashed(parse, &tokens[0], &item->name);
		return error;
	}

	/* A function alone, with its arguments inside the parentheses. */
	if (tokens[0].type != CSS_TOKEN_FUNCTION || timeline_component(tokens, count, 0) != count)
		return EINVAL;
	inside = count - 1U;
	if (inside > 0U && tokens[inside].type == CSS_TOKEN_CLOSE_PAREN)
		inside--;
	if (css_ident_equal(&tokens[0], "scroll"))
		return timeline_scroll(tokens + 1, inside, item);
	if (css_ident_equal(&tokens[0], "view"))
		return timeline_view(parse, tokens + 1, inside, item);

	/* Another function. */
	return EINVAL;
}

/* Reads one entry of a longhand's list. */
static int
timeline_item(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_timeline_item *item)
{
	size_t at;
	int axis;
	int error;

	/* Nothing is no entry. */
	if (count == 0U)
		return EINVAL;
	if (property == CSS_PROP_ANIMATION_TIMELINE)
		return timeline_use(parse, tokens, count, item);

	/* A range's edge. */
	at = 0;
	if (property == CSS_PROP_ANIMATION_RANGE_START || property == CSS_PROP_ANIMATION_RANGE_END) {
		error = timeline_edge(parse, tokens, count, &at, item);
		if (error != 0)
			return error;
		return at == count ? 0 : EINVAL;
	}

	/* One or two insets. */
	if (property == CSS_PROP_VIEW_TIMELINE_INSET) {
		error = timeline_inset(parse, tokens, count, &at, item);
		if (error != 0)
			return error;
		return at == count ? 0 : EINVAL;
	}

	/* The rest are single words. */
	if (count != 1U)
		return EINVAL;
	if (property == CSS_PROP_SCROLL_TIMELINE_AXIS || property == CSS_PROP_VIEW_TIMELINE_AXIS) {
		axis = timeline_word(&tokens[0], timeline_axes, 4);
		if (axis < 0)
			return EINVAL;
		item->kind = (unsigned char)axis;
		return 0;
	}

	/* A name; the timelines' names may also be none. */
	if (property != CSS_PROP_TIMELINE_SCOPE && tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "none"))
		return 0;
	error = timeline_dashed(parse, &tokens[0], &item->name);
	return error;
}

/* Reads one entry of a shorthand into an entry for each longhand. */
static int
timeline_named(
	struct css_parse *parse,
	int shorthand,
	const struct css_token *tokens,
	size_t count,
	struct css_timeline_item *items)
{
	size_t at;
	int axis;
	int have_axis;
	int have_inset;
	int error;
	int slot;

	/* Nothing is no entry. */
	if (count == 0U)
		return EINVAL;

	/* A range: the start, then perhaps the end. */
	if (shorthand == CSS_TIMELINE_SHORT_RANGE) {
		at = 0;
		error = timeline_edge(parse, tokens, count, &at, &items[0]);
		if (error != 0)
			return error;
		at = timeline_space(tokens, count, at);
		if (at == count) {
			/* Without an end, a named start's range ends with that name; another ends normally. */
			if (items[0].kind >= CSS_RANGE_COVER)
				items[1].kind = items[0].kind;
			return 0;
		}
		error = timeline_edge(parse, tokens, count, &at, &items[1]);
		if (error != 0)
			return error;
		return at == count ? 0 : EINVAL;
	}

	/* A timeline: its name first, which may be none. */
	if (tokens[0].type != CSS_TOKEN_IDENT)
		return EINVAL;
	if (!css_ident_equal(&tokens[0], "none")) {
		error = timeline_dashed(parse, &tokens[0], &items[0].name);
		if (error != 0)
			return error;
	}

	/* The axis, and for a view timeline the insets, in any order. */
	items[1].kind = CSS_TIMELINE_BLOCK;
	for (slot = 0; slot < 2; slot++) {
		items[2].length[slot].kind = CSS_VALUE_KEYWORD;
		items[2].length[slot].keyword = CSS_UNIT_AUTO;
	}
	have_axis = 0;
	have_inset = 0;
	at = timeline_space(tokens, count, 1U);
	while (at < count) {
		axis = timeline_word(&tokens[at], timeline_axes, 4);
		if (axis >= 0 && !have_axis) {
			items[1].kind = (unsigned char)axis;
			have_axis = 1;
			at++;
		} else if (shorthand == CSS_TIMELINE_SHORT_VIEW && !have_inset) {
			error = timeline_inset(parse, tokens, count, &at, &items[2]);
			if (error != 0)
				return error;
			have_inset = 1;
		} else {
			return EINVAL;
		}
		at = timeline_space(tokens, count, at);
	}

	/* Succeeded: the entries. */
	return 0;
}

/*
 * Takes the next part of a list from *at to the comma after it or the end:
 * its place and length without the spaces around it.  Returns nonzero when a
 * comma follows.
 */
static int
timeline_next(
	const struct css_token *tokens,
	size_t count,
	size_t *at,
	size_t *from,
	size_t *length)
{
	size_t start;
	size_t end;

	/* Up to the comma outside every function. */
	start = timeline_space(tokens, count, *at);
	end = start;
	while (end < count && tokens[end].type != CSS_TOKEN_COMMA)
		end = timeline_component(tokens, count, end);
	*at = end + 1U;
	*from = start;
	while (end > start && tokens[end - 1U].type == CSS_TOKEN_WHITESPACE)
		end--;
	*length = end - start;

	/* A comma after it means another part. */
	return *at <= count;
}

/* Adds an entry to a list, keeping the ones a style has room for. */
static void
timeline_add(
	struct css_timeline_list *list,
	const struct css_timeline_item *item)
{
	/* The count of all, and the entries kept. */
	list->total++;
	if (list->count < CSS_ANIMATIONS)
		list->items[list->count++] = *item;
}

/* Appends an ASCII text. */
static int
timeline_ascii(
	const char *text,
	struct wb_units *out)
{
	uint16_t units[32];
	size_t length;

	/* Widens the characters (the words here are short). */
	for (length = 0; text[length] != '\0' && length < 32U; length++)
		units[length] = (unsigned char)text[length];
	return wb_units_append(out, units, length);
}

/* The text of a declared length: auto, or what was written (empty when none was). */
static struct css_timeline_text
timeline_declared_text(
	const struct css_timeline_item *item,
	int slot,
	const uint16_t *source)
{
	struct css_timeline_text text;

	/* auto is written in lower case however it was. */
	if (item->length[slot].kind == CSS_VALUE_KEYWORD && item->length[slot].keyword == CSS_UNIT_AUTO) {
		text.units = timeline_auto_units;
		text.length = 4U;
		return text;
	}
	text.units = source + item->from[slot];
	text.length = item->to[slot] - item->from[slot];
	return text;
}

/* Tells whether a text is an ASCII one. */
static int
timeline_text_is(
	const struct css_timeline_text *text,
	const char *ascii)
{
	size_t at;

	/* Character by character. */
	for (at = 0; at < text->length; at++) {
		if (ascii[at] == '\0' || text->units[at] != (unsigned char)ascii[at])
			return 0;
	}
	return ascii[at] == '\0';
}

/* Writes one entry of a longhand's declared list. */
static int
timeline_write_item(
	int property,
	const struct css_timeline_item *item,
	const uint16_t *source,
	struct wb_units *out)
{
	struct css_timeline_text texts[2];

	/* The texts of its lengths. */
	texts[0] = timeline_declared_text(item, 0, source);
	texts[1] = timeline_declared_text(item, 1, source);

	/* By the property. */
	switch (property) {
	case CSS_PROP_ANIMATION_TIMELINE:
		return css_timeline_write_use(item->kind, item->scroller, item->axis, item->name, texts, out);
	case CSS_PROP_ANIMATION_RANGE_START:
	case CSS_PROP_ANIMATION_RANGE_END:
		return css_timeline_write_edge(item->kind, &texts[0], property == CSS_PROP_ANIMATION_RANGE_START, out);
	case CSS_PROP_VIEW_TIMELINE_INSET:
		return css_timeline_write_inset(texts, out);
	case CSS_PROP_SCROLL_TIMELINE_AXIS:
	case CSS_PROP_VIEW_TIMELINE_AXIS:
		return css_timeline_write_axis(item->kind, out);
	default:
		if (item->name == NULL)
			return timeline_ascii("none", out);
		return css_serialize_ident(item->name, out);
	}
}

/* Writes a longhand's declared list. */
static int
timeline_write_longhand(
	int property,
	const struct css_timeline_list *list,
	const uint16_t *source,
	struct wb_units *out)
{
	unsigned at;
	int error;

	/* An empty list is timeline-scope's words. */
	if (list->count == 0U)
		return timeline_ascii(list->all != 0U ? "all" : "none", out);

	/* Each entry. */
	for (at = 0; at < list->count; at++) {
		if (at > 0U) {
			error = timeline_ascii(", ", out);
			if (error != 0)
				return error;
		}
		error = timeline_write_item(property, &list->items[at], source, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the list. */
	return 0;
}

/* Writes a shorthand's value from its longhands' lists, which are of one length. */
static int
timeline_write_shorthand(
	int shorthand,
	const struct css_timeline_list *const *lists,
	const uint16_t *const *sources,
	struct wb_units *out)
{
	const struct css_timeline_item *first;
	const struct css_timeline_item *second;
	struct css_timeline_text texts[2];
	unsigned at;
	int implied;
	int error;

	/* Each entry. */
	for (at = 0; at < lists[0]->count; at++) {
		if (at > 0U) {
			error = timeline_ascii(", ", out);
			if (error != 0)
				return error;
		}
		first = &lists[0]->items[at];
		second = &lists[1]->items[at];
		if (shorthand == CSS_TIMELINE_SHORT_RANGE) {
			/* The start, then the end unless the start already says it. */
			texts[0] = timeline_declared_text(first, 0, sources[0]);
			error = css_timeline_write_edge(first->kind, &texts[0], 1, out);
			texts[1] = timeline_declared_text(second, 0, sources[1]);
			if (first->kind >= CSS_RANGE_COVER)
				implied = second->kind == first->kind && (texts[1].length == 0U || timeline_text_is(&texts[1], "100%"));
			else
				implied = second->kind == CSS_RANGE_NORMAL;
			if (error == 0 && !implied)
				error = timeline_ascii(" ", out);
			if (error == 0 && !implied)
				error = css_timeline_write_edge(second->kind, &texts[1], 0, out);
		} else {
			/* The name, then the axis unless it is block, then the insets unless both are auto. */
			error = timeline_write_item(CSS_PROP_SCROLL_TIMELINE_NAME, first, sources[0], out);
			if (error == 0 && second->kind != CSS_TIMELINE_BLOCK) {
				error = timeline_ascii(" ", out);
				if (error == 0)
					error = css_timeline_write_axis(second->kind, out);
			}
			if (error == 0 && shorthand == CSS_TIMELINE_SHORT_VIEW) {
				texts[0] = timeline_declared_text(&lists[2]->items[at], 0, sources[2]);
				texts[1] = timeline_declared_text(&lists[2]->items[at], 1, sources[2]);
				if (!timeline_text_is(&texts[0], "auto") || !timeline_text_is(&texts[1], "auto")) {
					error = timeline_ascii(" ", out);
					if (error == 0)
						error = css_timeline_write_inset(texts, out);
				}
			}
		}
		if (error != 0)
			return error;
	}

	/* Succeeded: the value. */
	return 0;
}

/* Tokenizes a value: *first and *count say where it is without the spaces around it. */
static int
timeline_tokens(
	struct wb_arena *arena,
	const uint16_t *units,
	size_t length,
	struct css_token **tokens,
	size_t *count,
	size_t *first)
{
	size_t end;
	int error;

	/* The tokens. */
	*count = 0;
	*first = 0;
	error = css_tokenize(arena, units, length, tokens, &end);
	if (error != 0)
		return error;

	/* Trims the end and the start. */
	while (end > 0U && ((*tokens)[end - 1U].type == CSS_TOKEN_EOF || (*tokens)[end - 1U].type == CSS_TOKEN_WHITESPACE))
		end--;
	*first = timeline_space(*tokens, end, 0);
	*count = end - *first;

	/* Succeeded: the value's tokens. */
	return 0;
}
