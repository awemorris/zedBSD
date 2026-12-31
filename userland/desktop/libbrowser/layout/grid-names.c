/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Named grid lines and areas: turns the named lines and named spans of a
 * grid container's children into line numbers before the grid places them.
 *
 * A line's names are the ones its template gives it, and for each named
 * area of grid-template-areas, NAME-start on the area's first line and
 * NAME-end on its last on both axes.  A name alone on a start (or an end)
 * first looks for a NAME-start (or NAME-end) line; then it is the first
 * line of that name.  When there are fewer lines of a name than counted,
 * every implicit line after the explicit grid is taken to have it.  A
 * named span counts lines of its name from the other, definite line, and
 * one track when that line is not definite either.  Lines before the
 * explicit grid are not made: a count that runs off the start resolves to
 * the first line.
 * https://drafts.csswg.org/css-grid-2/#line-placement
 */

#include "layout/layout.h"

#include <errno.h>
#include <string.h>

/* A line left auto while lines are worked out (a real line can be 0 or negative: before the grid). */
#define GRID_NAMES_AUTO	(-1000000)

static int grid_names_explicit(const struct css_style *style, int columns);
static int grid_names_has(const struct css_style *style, int columns, int line, const struct vm_string *name, const char *suffix);
static int grid_names_template_has(const struct css_name_lines *names, int tracks, const struct css_track_repeat *repeat, int line, const struct vm_string *name, const char *suffix);
static int grid_names_range(const struct css_line_names *names, int first, int last, const struct vm_string *name, const char *suffix);
static int grid_names_area_edge(const struct css_grid_areas *areas, int columns, int line, const struct vm_string *name, const char *suffix);
static int grid_names_outer_area_edge(const struct css_grid_area_edge *edges, int count, int line, const struct vm_string *name, const char *suffix);
static int grid_names_equal(const struct vm_string *atom, const struct vm_string *base, const char *suffix);
static int grid_names_edge(const struct vm_string *name, const char *suffix, const struct vm_string *area, const char *edge);
static int grid_names_find(const struct css_style *style, int columns, const struct vm_string *name, const char *suffix, int count);
static int grid_names_count_from(const struct css_style *style, int columns, const struct vm_string *name, int from, int count, int forward);
static int grid_names_axis(const struct css_style *style, int columns, struct css_grid_place *place);
static int grid_names_prepend(struct layout_tree *tree, struct layout_box *box, int columns, int count);
static void grid_names_clamp(struct css_grid_place *place, int lines, int positioned);
static void grid_names_settle(struct css_grid_place *place);
static int grid_names_hold(int number);
static void grid_names_copy(const struct css_line_names *names, int first, int last, struct css_line_names *out);
static void grid_names_drop(struct css_track *tracks, int *track_count, struct css_track_repeat *repeat, int count, int left);
static int grid_names_same(const struct css_grid_place *left, const struct css_grid_place *right);

/*
 * Puts back what a layout before this one resolved, as a layout with other
 * repeat counts finds other lines: the children's lines are the ones their
 * styles give, and the implicit tracks put before the template go.  Returns
 * 0 or ENOMEM.
 */
int
layout_grid_names_restore(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_box *child;
	struct css_style *style;
	int column;
	int row;

	/* The template without the tracks in front of it. */
	if (box->own_columns != NULL && (box->grid_leading_columns > 0 || box->grid_leading_rows > 0)) {
		style = layout_style_w(tree, box);
		if (style == NULL)
			return ENOMEM;
		grid_names_drop(box->own_columns, &style->column_count, &style->column_repeat,
		    box->grid_leading_columns, box->grid_prepended_columns);
		grid_names_drop(box->own_rows, &style->row_count, &style->row_repeat,
		    box->grid_leading_rows, box->grid_prepended_rows);
	}
	box->grid_leading_columns = 0;
	box->grid_leading_rows = 0;

	/* Each child's lines, unless its style has been given others since the grid last wrote them. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!child->grid_placed)
			continue;
		child->grid_placed = 0;
		style = layout_style_w(tree, child);
		if (style == NULL)
			return ENOMEM;
		column = grid_names_same(&style->grid_column, &child->grid_settled[0]);
		row = grid_names_same(&style->grid_row, &child->grid_settled[1]);
		if (!column || !row)
			continue;
		style->grid_column = child->grid_written[0];
		style->grid_row = child->grid_written[1];
	}

	/* Succeeded: the box is as it was before its lines were resolved. */
	return 0;
}

/*
 * Resolves the lines of a grid container's children to positive line
 * numbers on both axes: named lines and spans, and line numbers counted
 * from the end.  A line before the explicit grid makes implicit tracks
 * before it: the template gets them in front (sized like implicit tracks)
 * and every line moves on by as many.  The children's styles are the
 * layout's own; what was written in them is kept, so that the next layout
 * counts again from the lines as written.  Returns 0 or ENOMEM.
 */
int
layout_grid_names(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_box *child;
	struct css_style *style;
	int column_first;
	int row_first;
	int first;
	int error;

	/* The lines and the template as written (a subgrid's parent asks for its lines before the subgrid is laid out). */
	error = layout_grid_names_restore(tree, box);
	if (error != 0)
		return error;

	/* Each child's lines, and the first line any item in the flow reaches. */
	column_first = 1;
	row_first = 1;
	for (child = box->first_child; child != NULL; child = child->next) {
		style = layout_style_w(tree, child);
		if (style == NULL)
			return ENOMEM;
		child->grid_written[0] = style->grid_column;
		child->grid_written[1] = style->grid_row;
		first = grid_names_axis(box->style, 1, &style->grid_column);
		if (box->subgrid_column_span > 0)
			grid_names_clamp(&style->grid_column, box->subgrid_column_span + 1, child->out_of_flow);
		else if (!child->out_of_flow && first < column_first)
			column_first = first;
		first = grid_names_axis(box->style, 0, &style->grid_row);
		if (box->subgrid_row_span > 0)
			grid_names_clamp(&style->grid_row, box->subgrid_row_span + 1, child->out_of_flow);
		else if (!child->out_of_flow && first < row_first)
			row_first = first;
	}

	/* Implicit tracks before the explicit grid, and every line moved past them. */
	if (column_first < 1) {
		error = grid_names_prepend(tree, box, 1, 1 - column_first);
		if (error != 0)
			return error;
	}
	if (row_first < 1) {
		error = grid_names_prepend(tree, box, 0, 1 - row_first);
		if (error != 0)
			return error;
	}

	/* What is still at or before line 0 is out of the grid: auto. */
	for (child = box->first_child; child != NULL; child = child->next) {
		style = layout_style_w(tree, child);
		if (style == NULL)
			return ENOMEM;
		grid_names_settle(&style->grid_column);
		grid_names_settle(&style->grid_row);
		child->grid_settled[0] = style->grid_column;
		child->grid_settled[1] = style->grid_row;
		child->grid_placed = 1;
	}
	return 0;
}

/*
 * Gives the template's names of one line of a grid that is laid out: the
 * line counts from 0 over the implicit tracks in front and an automatic
 * repeat's tracks put in count times, neither of which the list of names
 * holds.  A line of no name (an implicit one) gives none.
 */
void
layout_grid_names_line(
	const struct layout_box *box,
	int columns,
	int line,
	struct css_line_names *out)
{
	const struct css_name_lines *names;
	const struct css_track_repeat *repeat;
	const struct css_line_names *named;
	int leading;
	int at;
	int end;

	/* The axis. */
	names = box->style->row_names;
	repeat = &box->style->row_repeat;
	leading = box->grid_leading_rows;
	if (columns) {
		names = box->style->column_names;
		repeat = &box->style->column_repeat;
		leading = box->grid_leading_columns;
	}

	/* The line and the repeat's place in the template without the implicit tracks in front. */
	at = repeat->at - leading;
	line -= leading;
	memset(out, 0, sizeof(*out));

	/* The line in the template as written; one between two repetitions has the names of the repeat's end and of its start. */
	if (repeat->length > 0 && repeat->count > 1) {
		end = at + repeat->length * repeat->count;
		if (line > at && line < end) {
			if ((line - at) % repeat->length == 0) {
				named = css_name_line(names, at + repeat->length);
				grid_names_copy(named, 0, repeat->name_end, out);
				named = css_name_line(names, at);
				grid_names_copy(named, repeat->name_prefix, CSS_LINE_NAMES, out);
				return;
			}
			line = at + (line - at) % repeat->length;
		} else if (line >= end) {
			line -= repeat->length * (repeat->count - 1);
		}
	}

	/* The names of the written line. */
	named = css_name_line(names, line);
	grid_names_copy(named, 0, CSS_LINE_NAMES, out);
}

/* Adds one line's names, from first up to last, to a list. */
static void
grid_names_copy(
	const struct css_line_names *names,
	int first,
	int last,
	struct css_line_names *out)
{
	int index;

	/* A line with no name has none of them. */
	if (names == NULL)
		return;

	/* Each name in the range that the list has room for. */
	if (last > names->count)
		last = names->count;
	for (index = first; index < last && out->count < CSS_LINE_NAMES; index++)
		out->names[out->count++] = names->names[index];
}

/*
 * Takes the count tracks that were put before an axis's template off it
 * again, when the template still has the left tracks it had with them.
 */
static void
grid_names_drop(
	struct css_track *tracks,
	int *track_count,
	struct css_track_repeat *repeat,
	int count,
	int left)
{
	/* A template that was put back whole since (a writing mode's style, a position fallback) has nothing in front. */
	if (count <= 0 || *track_count != left)
		return;

	/* The tracks behind move up. */
	memmove(tracks, tracks + count, (size_t)(*track_count - count) * sizeof(*tracks));
	*track_count -= count;
	if (repeat->length > 0)
		repeat->at -= count;
}

/* Tells whether two places are the same. */
static int
grid_names_same(
	const struct css_grid_place *left,
	const struct css_grid_place *right)
{
	/* The lines and the spans. */
	if (left->start != right->start || left->end != right->end)
		return 0;
	if (left->start_span != right->start_span || left->end_span != right->end_span)
		return 0;

	/* The names (atoms, one for each name). */
	return left->start_name == right->start_name && left->end_name == right->end_name;
}

/*
 * Resolves one axis of a place to line numbers (definite lines may be 0 or
 * negative: before the explicit grid; auto is GRID_NAMES_AUTO) and reports
 * the first line the place reaches (1 when it reaches none before the grid).
 */
static int
grid_names_axis(
	const struct css_style *style,
	int columns,
	struct css_grid_place *place)
{
	int explicit_lines;
	int count;
	int first;

	/* The numbers as written are held inside the most tracks, so what is counted from them stays small. */
	place->start = grid_names_hold(place->start);
	place->end = grid_names_hold(place->end);
	place->start_span = grid_names_hold(place->start_span);
	place->end_span = grid_names_hold(place->end_span);

	/* Numbered lines counted from the end are counted from the start. */
	explicit_lines = grid_names_explicit(style, columns) + 1;
	if (place->start_name == NULL && place->start_span == 0) {
		if (place->start < 0)
			place->start = explicit_lines + 1 + place->start;
		else if (place->start == 0)
			place->start = GRID_NAMES_AUTO;
	}
	if (place->end_name == NULL && place->end_span == 0) {
		if (place->end < 0)
			place->end = explicit_lines + 1 + place->end;
		else if (place->end == 0)
			place->end = GRID_NAMES_AUTO;
	}

	/* A named start line: NAME-start for a name alone, else the count-th line of the name. */
	if (place->start_name != NULL && place->start_span == 0) {
		count = place->start;
		if (count == 0) {
			count = grid_names_find(style, columns, place->start_name, "-start", 1);
			if (count == GRID_NAMES_AUTO)
				count = grid_names_find(style, columns, place->start_name, NULL, 1);
		} else {
			count = grid_names_find(style, columns, place->start_name, NULL, count);
		}
		place->start = count;
		place->start_name = NULL;
	}

	/* A named end line: NAME-end for a name alone, else the count-th line of the name. */
	if (place->end_name != NULL && place->end_span == 0) {
		count = place->end;
		if (count == 0) {
			count = grid_names_find(style, columns, place->end_name, "-end", 1);
			if (count == GRID_NAMES_AUTO)
				count = grid_names_find(style, columns, place->end_name, NULL, 1);
		} else {
			count = grid_names_find(style, columns, place->end_name, NULL, count);
		}
		place->end = count;
		place->end_name = NULL;
	}

	/* A span on an auto side keeps it auto. */
	if (place->start_span != 0 && place->start_name == NULL)
		place->start = GRID_NAMES_AUTO;
	if (place->end_span != 0 && place->end_name == NULL)
		place->end = GRID_NAMES_AUTO;

	/* A named start span counts back from a definite end. */
	if (place->start_name != NULL) {
		place->start = GRID_NAMES_AUTO;
		if (place->end != GRID_NAMES_AUTO) {
			place->start = grid_names_count_from(style, columns, place->start_name, place->end, place->start_span, 0);
			place->start_span = 0;
		} else {
			place->start_span = 1;
		}
		place->start_name = NULL;
	}

	/* A named end span counts on from a definite start. */
	if (place->end_name != NULL) {
		place->end = GRID_NAMES_AUTO;
		if (place->start != GRID_NAMES_AUTO) {
			place->end = grid_names_count_from(style, columns, place->end_name, place->start, place->end_span, 1);
			place->end_span = 0;
		} else {
			place->end_span = 1;
		}
		place->end_name = NULL;
	}

	/* The first line reached: the definite lines, and a span back from a definite end. */
	first = 1;
	if (place->start != GRID_NAMES_AUTO && place->start < first)
		first = place->start;
	if (place->end != GRID_NAMES_AUTO && place->end < first)
		first = place->end;
	if (place->start == GRID_NAMES_AUTO && place->end != GRID_NAMES_AUTO && place->start_span > 0 &&
	    place->end - place->start_span < first)
		first = place->end - place->start_span;
	if (place->start == GRID_NAMES_AUTO && place->end != GRID_NAMES_AUTO && place->start_span == 0 &&
	    place->end_span == 0 && place->end - 1 < first)
		first = place->end - 1;

	/* The first line. */
	return first;
}

/*
 * Puts count implicit tracks before an axis's template (the implicit track
 * sizes, from the last backwards) and moves every child's lines past them.  Returns 0 or ENOMEM.
 */
static int
grid_names_prepend(
	struct layout_tree *tree,
	struct layout_box *box,
	int columns,
	int count)
{
	struct css_style *style;
	struct css_style *child_style;
	struct layout_box *child;
	struct css_grid_place *place;
	struct css_track *tracks;
	struct css_track_repeat *repeat;
	const struct css_track *pattern;
	int *track_count;
	int pattern_count;
	int index;
	int error;

	/* The axis. */
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	tracks = box->own_rows;
	track_count = &style->row_count;
	repeat = &style->row_repeat;
	pattern = style->auto_rows;
	pattern_count = style->auto_row_count;
	if (columns) {
		tracks = box->own_columns;
		track_count = &style->column_count;
		repeat = &style->column_repeat;
		pattern = style->auto_columns;
		pattern_count = style->auto_column_count;
	}

	/* A box with no copies of its own has no template to move on (its tracks are never written). */
	if (tracks == NULL)
		return 0;

	/* No more tracks than the template keeps. */
	if (count > CSS_TRACKS - *track_count)
		count = CSS_TRACKS - *track_count;
	if (count <= 0)
		return 0;

	/* Room for the tracks in front, which may move the template's tracks. */
	error = layout_box_tracks_room(tree, box, columns, *track_count + count);
	if (error != 0)
		return error;
	tracks = box->own_rows;
	if (columns)
		tracks = box->own_columns;

	/* The template moves on; the tracks in front cycle the implicit sizes backwards. */
	memmove(tracks + count, tracks, (size_t)*track_count * sizeof(*tracks));
	for (index = 0; index < count; index++) {
		memset(&tracks[index], 0, sizeof(tracks[index]));
		tracks[index].kind = CSS_TRACK_AUTO;
		tracks[index].minimum.unit = CSS_UNIT_AUTO;
		if (pattern_count > 0)
			tracks[index] = pattern[(pattern_count - (count - index) % pattern_count) % pattern_count];
	}
	*track_count += count;
	if (repeat->length > 0)
		repeat->at += count;
	if (columns) {
		box->grid_leading_columns += count;
		box->grid_prepended_columns = *track_count;
	} else {
		box->grid_leading_rows += count;
		box->grid_prepended_rows = *track_count;
	}

	/* Every definite line moves on as far. */
	for (child = box->first_child; child != NULL; child = child->next) {
		child_style = layout_style_w(tree, child);
		if (child_style == NULL)
			return ENOMEM;
		place = &child_style->grid_row;
		if (columns)
			place = &child_style->grid_column;
		if (place->start != GRID_NAMES_AUTO)
			place->start += count;
		if (place->end != GRID_NAMES_AUTO)
			place->end += count;
	}
	return 0;
}

/*
 * Keeps a place of a subgrid's axis inside its lines (1 to lines): a
 * subgrid has no implicit tracks, so a line outside them is the nearest
 * one, and a place left with no width takes the track next to it.
 */
static void
grid_names_clamp(
	struct css_grid_place *place,
	int lines,
	int positioned)
{
	int start;
	int end;
	int swap;

	/* A positioned box keeps an auto side (the containing block's edge): each line is held inside alone. */
	start = place->start;
	end = place->end;
	if (positioned) {
		if (start != GRID_NAMES_AUTO)
			place->start = start < 1 ? 1 : (start > lines ? lines : start);
		if (end != GRID_NAMES_AUTO)
			place->end = end < 1 ? 1 : (end > lines ? lines : end);
		return;
	}

	/* Only a place with a definite line is clamped; the span beside it is worked out first. */
	if (start == GRID_NAMES_AUTO && end == GRID_NAMES_AUTO)
		return;
	if (start != GRID_NAMES_AUTO && end == GRID_NAMES_AUTO)
		end = start + (place->end_span > 0 ? place->end_span : 1);
	else if (start == GRID_NAMES_AUTO && end != GRID_NAMES_AUTO)
		start = end - (place->start_span > 0 ? place->start_span : 1);

	/* A reversed pair is the other way round. */
	if (start > end) {
		swap = start;
		start = end;
		end = swap;
	}

	/* Both lines inside; where they met, the track next to them. */
	if (start < 1)
		start = 1;
	if (start > lines)
		start = lines;
	if (end < 1)
		end = 1;
	if (end > lines)
		end = lines;
	if (end == start) {
		if (start == lines)
			start--;
		else
			end++;
	}
	place->start = start;
	place->end = end;
	place->start_span = 0;
	place->end_span = 0;
}

/* Leaves a place in the grid layout's terms: lines from 1, 0 for auto (a line still before the grid is auto). */
static void
grid_names_settle(
	struct css_grid_place *place)
{
	/* The start. */
	if (place->start == GRID_NAMES_AUTO || place->start < 1)
		place->start = 0;

	/* The end. */
	if (place->end == GRID_NAMES_AUTO || place->end < 1)
		place->end = 0;
}

/* Holds a line's number or a span inside the most tracks, either way. */
static int
grid_names_hold(
	int number)
{
	if (number > LAYOUT_GRID_TRACKS)
		return LAYOUT_GRID_TRACKS;
	if (number < -LAYOUT_GRID_TRACKS)
		return -LAYOUT_GRID_TRACKS;
	return number;
}

/* The number of explicit tracks on an axis: the template's, or more when the named areas need them. */
static int
grid_names_explicit(
	const struct css_style *style,
	int columns)
{
	int count;

	/* The template's tracks. */
	count = style->row_count;
	if (columns)
		count = style->column_count;

	/* The areas' tracks, when there are more. */
	if (style->areas != NULL) {
		if (columns && style->areas->columns > count)
			count = style->areas->columns;
		if (!columns && style->areas->rows > count)
			count = style->areas->rows;
	}

	/* The explicit tracks. */
	return count;
}

/*
 * Finds the line of a name (with a suffix, NULL for none) that a count
 * picks: the count-th from the first line, or from the last when it is
 * negative.  Implicit lines after the explicit grid all have the name
 * when the explicit ones run out, and so do those before it counting
 * back (a suffixed name looked up for an area does not; GRID_NAMES_AUTO
 * then means none).
 */
static int
grid_names_find(
	const struct css_style *style,
	int columns,
	const struct vm_string *name,
	const char *suffix,
	int count)
{
	int last;
	int line;
	int found;
	int has;

	/* The explicit lines are 1 to last. */
	last = grid_names_explicit(style, columns) + 1;

	/* Counting from the first line. */
	if (count > 0) {
		found = 0;
		for (line = 1; line <= last; line++) {
			has = grid_names_has(style, columns, line, name, suffix);
			if (!has)
				continue;
			found++;
			if (found == count)
				return line;
		}

		/* An area's edge that is not there; otherwise the implicit lines carry on the count. */
		if (suffix != NULL)
			return GRID_NAMES_AUTO;
		return last + (count - found);
	}

	/* Counting from the last line. */
	found = 0;
	for (line = last; line >= 1; line--) {
		has = grid_names_has(style, columns, line, name, suffix);
		if (!has)
			continue;
		found--;
		if (found == count)
			return line;
	}

	/* The implicit lines before the grid carry on the count. */
	if (suffix != NULL)
		return GRID_NAMES_AUTO;
	return 1 + (count - found);
}

/*
 * Counts count lines of a name from a definite line, on (forward) or
 * back; the implicit lines before and after the grid all have the name.
 */
static int
grid_names_count_from(
	const struct css_style *style,
	int columns,
	const struct vm_string *name,
	int from,
	int count,
	int forward)
{
	int last;
	int line;
	int found;
	int has;

	/* The explicit lines are 1 to last. */
	last = grid_names_explicit(style, columns) + 1;
	found = 0;

	/* Forward: the explicit lines after the start, then the implicit ones. */
	if (forward) {
		for (line = from + 1; line <= last; line++) {
			has = grid_names_has(style, columns, line, name, NULL);
			if (!has)
				continue;
			found++;
			if (found == count)
				return line;
		}
		if (from + 1 > last)
			return from + (count - found);
		return last + (count - found);
	}

	/* Back from the end. */
	for (line = from - 1; line >= 1; line--) {
		has = grid_names_has(style, columns, line, name, NULL);
		if (!has)
			continue;
		found++;
		if (found == count)
			return line;
	}

	/* The implicit lines before the grid carry on the count. */
	if (from < 1)
		return from - count;
	return 1 - (count - found);
}

/* Tells whether an explicit line has a name (with a suffix, NULL for none). */
static int
grid_names_has(
	const struct css_style *style,
	int columns,
	int line,
	const struct vm_string *name,
	const char *suffix)
{
	const struct css_name_lines *names;
	const struct css_track_repeat *repeat;
	int tracks;
	int same;

	/* The template's names of the line (in the template as written, before the repeats were counted). */
	names = style->row_names;
	tracks = style->row_count;
	repeat = &style->row_repeat;
	if (columns) {
		names = style->column_names;
		tracks = style->column_count;
		repeat = &style->column_repeat;
	}
	if (names != NULL) {
		same = grid_names_template_has(names, tracks, repeat, line - 1, name, suffix);
		if (same)
			return 1;
	}

	/* The implicit NAME-start and NAME-end of the named areas. */
	same = grid_names_area_edge(style->areas, columns, line, name, suffix);
	if (same)
		return 1;

	/* A subgrid has the implicit names of ancestor areas on the lines it shares. */
	if (columns)
		same = grid_names_outer_area_edge(style->column_outer_areas, style->column_outer_area_count, line, name, suffix);
	else
		same = grid_names_outer_area_edge(style->row_outer_areas, style->row_outer_area_count, line, name, suffix);
	if (same)
		return 1;

	/* The line does not have the name. */
	return 0;
}

/*
 * Tells whether a line of a template (index from 0, after layout put an
 * automatic repeat's tracks in count times) has a name: a line inside the
 * repeat has the names of its line in the repeat as written, and a line
 * between two repetitions the repeat's own last-line and first-line names.
 */
static int
grid_names_template_has(
	const struct css_name_lines *names,
	int tracks,
	const struct css_track_repeat *repeat,
	int line,
	const struct vm_string *name,
	const char *suffix)
{
	const struct css_line_names *named;
	int original;
	int written;
	int offset;
	int end;
	int same;

	/* The line in the template as written. */
	original = line;
	if (repeat->length > 0 && repeat->count > 1) {
		end = repeat->at + repeat->length * repeat->count;
		if (line > repeat->at && line < end) {
			offset = (line - repeat->at) % repeat->length;
			if (offset == 0) {
				/* Between two repetitions: the last line's own names, then the first line's. */
				named = css_name_line(names, repeat->at + repeat->length);
				same = grid_names_range(named, 0, repeat->name_end, name, suffix);
				if (same)
					return 1;
				named = css_name_line(names, repeat->at);
				same = grid_names_range(named, repeat->name_prefix, CSS_LINE_NAMES, name, suffix);
				return same;
			}
			original = repeat->at + offset;
		} else if (line >= end) {
			original = line - repeat->length * (repeat->count - 1);
		}
	}

	/* Lines past the template as written have no names. */
	written = tracks;
	if (repeat->length > 0 && repeat->count > 1)
		written = tracks - repeat->length * (repeat->count - 1);
	if (original < 0 || original > written)
		return 0;

	/* Succeeded: whether the written line has the name. */
	named = css_name_line(names, original);
	same = grid_names_range(named, 0, CSS_LINE_NAMES, name, suffix);
	return same;
}

/* Tells whether one of a line's names, from first up to last, is the name looked for (with its suffix). */
static int
grid_names_range(
	const struct css_line_names *names,
	int first,
	int last,
	const struct vm_string *name,
	const char *suffix)
{
	int index;
	int same;

	/* A line with no name has none of them. */
	if (names == NULL)
		return 0;

	/* Each name in the range. */
	if (last > names->count)
		last = names->count;
	for (index = first; index < last; index++) {
		same = grid_names_equal(names->names[index], name, suffix);
		if (same)
			return 1;
	}

	/* None of them. */
	return 0;
}

/*
 * Tells whether a line is a named area's NAME-start or NAME-end line and
 * that is the name looked for (with its suffix).
 */
static int
grid_names_area_edge(
	const struct css_grid_areas *areas,
	int columns,
	int line,
	const struct vm_string *name,
	const char *suffix)
{
	struct vm_string *cell;
	struct vm_string *beside;
	int row;
	int column;
	int first;
	int after;
	int same;

	/* No areas, no implicit names. */
	if (areas == NULL)
		return 0;

	/* Each area by its cells: the first line before its first cell, the last after its last. */
	for (row = 0; row < areas->rows; row++) {
		for (column = 0; column < areas->columns; column++) {
			cell = css_grid_area_at(areas, row, column);
			if (cell == NULL)
				continue;

			/* The cell's lines on this axis. */
			first = row + 1;
			if (columns)
				first = column + 1;
			after = first + 1;

			/* NAME-start before the cell when no cell of the area comes before it. */
			if (line == first) {
				/* The cell before it on this axis (none past the edge). */
				if (columns)
					beside = css_grid_area_at(areas, row, column - 1);
				else
					beside = css_grid_area_at(areas, row - 1, column);
				if (beside == cell)
					continue;
				same = grid_names_edge(name, suffix, cell, "-start");
				if (same)
					return 1;
			}

			/* NAME-end after the cell when no cell of the area comes after it. */
			if (line == after) {
				/* The cell after it on this axis (none past the edge). */
				if (columns)
					beside = css_grid_area_at(areas, row, column + 1);
				else
					beside = css_grid_area_at(areas, row + 1, column);
				if (beside == cell)
					continue;
				same = grid_names_edge(name, suffix, cell, "-end");
				if (same)
					return 1;
			}
		}
	}

	/* No area has the line on its edge with that name. */
	return 0;
}

/* Tells whether a line is an inherited area's NAME-start or NAME-end line in a subgrid. */
static int
grid_names_outer_area_edge(
	const struct css_grid_area_edge *edges,
	int count,
	int line,
	const struct vm_string *name,
	const char *suffix)
{
	int index;
	int same;

	/* No inherited areas, no implicit edge names. */
	if (edges == NULL || count <= 0)
		return 0;

	/* Checks each inherited area's clamped start and end lines. */
	for (index = 0; index < count; index++) {
		if (line == edges[index].start) {
			same = grid_names_edge(name, suffix, edges[index].name, "-start");
			if (same)
				return 1;
		}
		if (line == edges[index].end) {
			same = grid_names_edge(name, suffix, edges[index].name, "-end");
			if (same)
				return 1;
		}
	}

	/* No inherited area places that name on this line. */
	return 0;
}

/*
 * Tells whether an area's implicit line name (the area's name and an edge,
 * -start or -end) is the name looked for (the name and its suffix).
 */
static int
grid_names_edge(
	const struct vm_string *name,
	const char *suffix,
	const struct vm_string *area,
	const char *edge)
{
	int same;

	/* A suffixed name: the area's own name with the same edge. */
	if (suffix != NULL) {
		if (name != area)
			return 0;
		same = strcmp(suffix, edge);
		if (same != 0)
			return 0;
		return 1;
	}

	/* A plain name: the area's name with the edge written out. */
	same = grid_names_equal(name, area, edge);
	if (!same)
		return 0;

	/* Succeeded: the line has the name. */
	return 1;
}

/* Tells whether an atom is base followed by suffix (NULL for none). */
static int
grid_names_equal(
	const struct vm_string *atom,
	const struct vm_string *base,
	const char *suffix)
{
	size_t extra;
	size_t index;

	/* The same atom when there is no suffix. */
	if (suffix == NULL)
		return atom == base;

	/* The base's characters, then the suffix's. */
	extra = strlen(suffix);
	if (atom->length != base->length + extra)
		return 0;
	for (index = 0; index < base->length; index++) {
		if (vm_string_at(atom, index) != vm_string_at(base, index))
			return 0;
	}
	for (index = 0; index < extra; index++) {
		if (vm_string_at(atom, base->length + index) != (uint16_t)(unsigned char)suffix[index])
			return 0;
	}

	/* Succeeded: the atom is the suffixed base. */
	return 1;
}
