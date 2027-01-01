/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The HTML inside the <foreignObject> elements of an svg whose picture a box shows.
 *
 * The picture is drawn into a bitmap, which cannot hold HTML; the HTML is laid out and painted as the page's own
 * boxes are.  Each foreignObject gets a box under the svg's: an absolute block as wide and as high as the
 * foreignObject's rectangle, cutting what is inside it, whose one transform scales and turns it to where the svg's
 * viewBox and the groups around it put the rectangle.  The svg's box is the containing block of these.  What the
 * foreignObject is placed by is written when the svg is laid out (its size is known then): layout_svg_foreign_fit.
 *
 * Boxes of the HTML are drawn above the picture's shapes, whatever the order of the elements in the svg is, and the
 * svg's own opacity and filter do not reach them.  A box that a clip path, a mask or an opacity around it covers
 * (its own clip path or url() mask too) is masked by what the picture shows of it (page_svg_cover), so those cut and
 * fade it, and the shapes painted after it hide it; a box with nothing around it stays above every shape, and a
 * filter or a blend mode reaches neither.  The boxes are painted in the layer of the positioned boxes, so they
 * also come above the text of the page that follows the svg and overlaps it.  The svg cuts them at its content box
 * (the box's overflow is hidden once it has them).  The transforms of the foreignObject and of the groups around it,
 * from their styles (of which the transform attribute is a part), place the box as they place the picture's shapes.
 * A foreignObject cuts what is in it at its rectangle unless its overflow is visible; a covered one always does, as its
 * mask is as large as the rectangle.  A foreignObject inside a nested <svg> is not shown, nor is one whose display is contents.  Only the children of a <g>, an <a> and, of a <switch>,
 * the first one whose conditional processing attributes hold are looked at (the elements a picture does not draw, as
 * <defs> and <symbol>, are not).  A transform that scales the svg itself scales them with it, about its
 * transform-origin.
 */

#include "layout/layout.h"
#include "layout/ahead.h"
#include "svg/svg-values.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* How deep the groups of an svg are walked, and how many elements one svg's walk looks at. */
#define FOREIGN_DEPTH_MAX	64
#define FOREIGN_VISITS_MAX	20000

/* The furthest a filter of a covered foreignObject reaches out of its box (CSS pixels) as its cover spans it. */
#define LAYOUT_COVER_REACH	1024.0f

/* What the walk carries. */
struct foreign_run {
	struct layout_tree *tree;
	struct css_engine *css;
	struct layout_box *box;
	int visits;
};

static int foreign_children(struct foreign_run *run, const struct dom_node *node, const struct css_style *style, const struct layout_svg_fo_step *steps, int cover, int depth, int first_only);
static int foreign_visit(struct foreign_run *run, struct dom_element *element, const struct css_style *parent, const struct layout_svg_fo_step *steps, int cover, int depth);
static int foreign_step(struct foreign_run *run, const struct dom_element *element, const struct css_style *style, const struct layout_svg_fo_step **steps);
static int foreign_make(struct foreign_run *run, struct dom_element *element, const struct css_style *parent, const struct layout_svg_fo_step *steps, int cover, int depth);
static int foreign_url_attribute(const struct dom_element *element, const char *name);
static const char *foreign_attribute(const struct dom_element *element, const char *name, struct wb_buffer *buffer);
static int foreign_same_name(const struct vm_string *string, const char *name);
static int foreign_holds(const struct dom_element *element);
static int foreign_near(float value, float wanted);
static int foreign_exists(const struct dom_node *node, int depth);

/*
 * Makes the boxes of the foreignObject elements of an svg whose picture the box shows (an absolute block each,
 * under the svg's box), and marks the box; element is the svg, style its style.
 */
int
layout_svg_foreign_build(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	const struct css_style *style,
	struct layout_box *box,
	int depth)
{
	struct foreign_run run;
	int error;

	/* Nothing is walked when the document has no foreignObject, nor when the svg has none under it. */
	if (!element->node.document->svg_foreign_seen || !foreign_exists(&element->node, 0))
		return 0;

	/* The walk starts at the svg with no transform between it and its children. */
	run.tree = tree;
	run.css = css;
	run.box = box;
	run.visits = 0;
	error = foreign_children(&run, &element->node, style, NULL, 0, depth + 1, 0);
	return error;
}

/* Walks the children of a group (or the svg): each one that is a group, a switch's choice or a foreignObject. */
static int
foreign_children(
	struct foreign_run *run,
	const struct dom_node *node,
	const struct css_style *style,
	const struct layout_svg_fo_step *steps,
	int cover,
	int depth,
	int first_only)
{
	struct dom_node *child;
	struct dom_element *element;
	int error;

	/* Nested too deep, or past the elements one walk may look at, is left out. */
	if (depth > FOREIGN_DEPTH_MAX)
		return 0;
	for (child = node->first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)child;
		if (element->ns != DOM_NS_SVG)
			continue;
		if (++run->visits > FOREIGN_VISITS_MAX)
			return 0;

		/* A switch takes the first child whose conditions hold, and no other. */
		if (first_only) {
			if (!foreign_holds(element))
				continue;
			return foreign_visit(run, element, style, steps, cover, depth);
		}
		error = foreign_visit(run, element, style, steps, cover, depth);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Looks at one element: a group, a link or a switch is walked into with its style's transform, a foreignObject is made a box. */
static int
foreign_visit(
	struct foreign_run *run,
	struct dom_element *element,
	const struct css_style *parent,
	const struct layout_svg_fo_step *steps,
	int cover,
	int depth)
{
	struct css_style *own;
	int covers;
	int attribute;
	const struct dom_element *masked;
	int is_group;
	int is_switch;
	int is_foreign;
	int error;

	/* Only the elements that hold something to find are looked at. */
	is_foreign = element->tag == DOM_TAG_FOREIGNOBJECT;
	is_group = foreign_same_name(element->local_name, "g") || foreign_same_name(element->local_name, "a");
	is_switch = foreign_same_name(element->local_name, "switch");
	if (!is_foreign && !is_group && !is_switch)
		return 0;

	/* An element whose conditional processing attributes do not hold is not drawn, nor what is in it. */
	if (!foreign_holds(element))
		return 0;

	/* Its style: display none leaves out it and what it holds (a foreignObject whose display is contents is left out too, as CSS Display says). */
	own = malloc(sizeof(*own));
	if (own == NULL)
		return ENOMEM;
	error = layout_ahead_compute(run->tree->ahead, run->css, element, parent, own);
	if (error != 0) {
		free(own);
		return error;
	}
	if (own->display == CSS_DISPLAY_NONE || (is_foreign && own->display == CSS_DISPLAY_CONTENTS)) {
		free(own);
		return 0;
	}

	/*
	 * Whether the box of what it holds is covered: a group's clip path, mask or opacity, and a foreignObject's own
	 * url() clip path or mask of a <mask> (its own opacity, basic shape, gradient mask and image mask are its box's).
	 */
	if (is_foreign) {
		masked = NULL;
		if (own->mask_image != NULL)
			masked = layout_mask_element(element->node.document, own->mask_image);
		covers = 0;
		if (masked != NULL)
			covers = 1;
		else if (own->clip_url != NULL)
			covers = 1;
	} else {
		covers = css_style_covers(own);
	}

	/* So does an attribute of either that names one by url() (none names nothing). */
	attribute = foreign_url_attribute(element, "clip-path");
	if (!attribute)
		attribute = foreign_url_attribute(element, "mask");
	if (covers || attribute)
		cover = 1;

	/* Its style's transform, the transform attribute's among them, is the next step in. */
	error = foreign_step(run, element, own, &steps);
	if (error != 0) {
		free(own);
		return error;
	}

	/* A foreignObject has its box. */
	if (is_foreign) {
		free(own);
		return foreign_make(run, element, parent, steps, cover, depth);
	}

	/* A group, a link or a switch: the children go on with its transform. */
	error = foreign_children(run, &element->node, own, steps, cover, depth + 1, is_switch);
	free(own);
	return error;
}

/*
 * Adds a style's transform to the ones around it, when it has one (the list of functions is copied: the style goes).
 * A group, a link or a switch whose transform-box is its bounding box, which is not known here, keeps its transform
 * attribute alone; one whose display is contents has no transform.
 */
static int
foreign_step(
	struct foreign_run *run,
	const struct dom_element *element,
	const struct css_style *style,
	const struct layout_svg_fo_step **steps)
{
	struct layout_svg_fo_step *step;
	struct css_transform_op *ops;
	struct vec_matrix matrix;
	struct wb_buffer buffer;
	const char *text;
	size_t size;
	int attribute;
	int is_foreign;
	int error;

	/* An element whose display is contents has no box, and so no transform. */
	if (style->display == CSS_DISPLAY_CONTENTS)
		return 0;

	/* No function and no individual property leaves the chain as it is (transform: none wins over the attribute). */
	if (style->transform_op_count == 0 && style->transform_own == 0)
		return 0;

	/* A foreignObject's bounding box is its rectangle; a group has none here. */
	is_foreign = element->tag == DOM_TAG_FOREIGNOBJECT;
	attribute = !is_foreign && style->transform_box != CSS_TRANSFORM_BOX_VIEW;

	/* The attribute's matrix (an invalid one is ignored), or nothing. */
	if (attribute) {
		wb_buffer_init(&buffer);
		text = foreign_attribute(element, "transform", &buffer);
		error = EINVAL;
		if (text != NULL)
			error = svg_parse_transform(text, &matrix);
		wb_buffer_release(&buffer);
		if (error != 0)
			return 0;
	}

	/* The step, in the tree's memory. */
	step = wb_arena_zalloc(&run->tree->arena, sizeof(*step));
	if (step == NULL)
		return ENOMEM;

	if (attribute) {
		/* One matrix about the origin of the user space. */
		ops = wb_arena_zalloc(&run->tree->arena, sizeof(*ops));
		if (ops == NULL)
			return ENOMEM;
		ops->kind = CSS_TRANSFORM_MATRIX;
		ops->number[0] = matrix.a;
		ops->number[1] = matrix.b;
		ops->number[2] = matrix.c;
		ops->number[3] = matrix.d;
		ops->number[4] = matrix.e;
		ops->number[5] = matrix.f;
		step->parts.ops = ops;
		step->parts.op_count = 1;
		step->parts.origin[0].unit = CSS_UNIT_PX;
		step->parts.origin[1].unit = CSS_UNIT_PX;
		step->parts.zoom = 1.0f;
	} else {
		/* The parts of the style, a foreignObject's own measured in its rectangle for another transform-box. */
		css_transform_parts_of(style, &step->parts);
		step->own_box = style->transform_box != CSS_TRANSFORM_BOX_VIEW;

		/* The list is copied, as the style goes. */
		if (step->parts.op_count > 0) {
			size = (size_t)step->parts.op_count * sizeof(*ops);
			ops = wb_arena_alloc(&run->tree->arena, size);
			if (ops == NULL)
				return ENOMEM;
			memcpy(ops, step->parts.ops, size);
			step->parts.ops = ops;
		}
	}

	/* Succeeded: it is the innermost one. */
	step->outer = *steps;
	*steps = step;
	return 0;
}

/* Makes the box of a foreignObject under the svg's: its transforms kept for the layout of the svg, its HTML built as any. */
static int
foreign_make(
	struct foreign_run *run,
	struct dom_element *element,
	const struct css_style *parent,
	const struct layout_svg_fo_step *steps,
	int cover,
	int depth)
{
	struct layout_svg_fo *fo;
	struct layout_box *before;
	int error;

	/* The transforms around it (its rectangle is taken from its style as its box is made). */
	fo = wb_arena_zalloc(&run->tree->arena, sizeof(*fo));
	if (fo == NULL)
		return ENOMEM;
	fo->step = steps;
	fo->cover = cover;
	fo->op.kind = CSS_TRANSFORM_MATRIX;
	fo->op.number[0] = 1.0f;
	fo->op.number[3] = 1.0f;

	/* The element's box takes it as the box is made (the style engine is asked for it as any element's). */
	before = run->box->last_child;
	run->tree->foreign_next = fo;
	error = layout_build_element(run->tree, run->css, element, parent, run->box, depth);
	run->tree->foreign_next = NULL;
	if (error != 0)
		return error;

	/* The svg's box has foreignObject boxes under it when the element made one. */
	if (run->box->last_child != before)
		run->box->svg_foreign = 1;
	return 0;
}

/* Tells whether an element's attribute of a name names something by url(), as the svg's drawing reads it. */
static int
foreign_url_attribute(
	const struct dom_element *element,
	const char *name)
{
	struct wb_buffer buffer;
	const char *text;
	int differs;
	int named;

	/* The value past its leading spaces. */
	wb_buffer_init(&buffer);
	text = foreign_attribute(element, name, &buffer);
	named = 0;
	if (text != NULL) {
		while (*text == ' ')
			text++;
		differs = strncmp(text, "url(", 4);
		if (differs == 0)
			named = 1;
	}
	wb_buffer_release(&buffer);
	return named;
}

/*
 * Finds the <mask> element of a document that a url() of a mask names by its fragment, which the svg's drawing draws (an
 * image of its own, which the box draws, is not one).  NULL for none.
 */
struct dom_element *
layout_mask_element(
	struct dom_document *document,
	const struct vm_string *url)
{
	struct dom_element *found;
	struct dom_element *mask;
	struct wb_buffer buffer;
	const char *text;
	const char *fragment;
	int fragmented;
	int named;
	int error;

	/* Only a URL with a fragment names an element; the others are not turned into text. */
	fragmented = layout_url_names_fragment(url);
	if (!fragmented)
		return NULL;

	/* Turns the url into text. */
	wb_buffer_init(&buffer);
	error = vm_string_to_utf8(url, &buffer);
	if (error != 0) {
		wb_buffer_release(&buffer);
		return NULL;
	}
	text = wb_buffer_string(&buffer);

	/* Takes the element of its fragment's id. */
	mask = NULL;
	fragment = strchr(text, '#');
	if (fragment != NULL) {
		error = dom_document_first_id(document, fragment + 1, &found);
		if (error == 0 && found != NULL && found->ns == DOM_NS_SVG) {
			named = foreign_same_name(found->local_name, "mask");
			if (named)
				mask = found;
		}
	}
	wb_buffer_release(&buffer);

	/* Succeeded: the element, or NULL. */
	return mask;
}

/*
 * Tells whether a URL may name an element by its fragment: it has a '#', and is no data: URL, whose '#' is of its content
 * (and which may be a whole picture long).
 */
int
layout_url_names_fragment(
	const struct vm_string *url)
{
	const char *scheme;
	size_t index;
	uint16_t unit;

	/* A data: URL begins so (a resolved URL's scheme is in lower case). */
	scheme = "data:";
	for (index = 0; scheme[index] != '\0' && index < url->length; index++) {
		unit = vm_string_at(url, index);
		if (unit != (uint16_t)scheme[index])
			break;
	}
	if (scheme[index] == '\0')
		return 0;

	/* The fragment is at the end: the '#' is looked for from there. */
	for (index = url->length; index > 0; index--) {
		unit = vm_string_at(url, index - 1U);
		if (unit == '#')
			return 1;
	}

	/* Succeeded: no fragment. */
	return 0;
}

/*
 * Gives how far the blur() and drop-shadow() of a covered foreignObject's box
 * reach out of its border box (CSS pixels: left, top, right, bottom), each
 * kept within LAYOUT_COVER_REACH.  Its cover covers that much around the box,
 * so a shadow that leaves the box is masked as the svg masks it and not cut.
 */
void
layout_svg_cover_reach(
	const struct layout_box *box,
	float reach[4])
{
	const struct css_filter *filter;
	float spread;
	float shift_x;
	float shift_y;
	int index;
	int side;

	/* Each filter that spreads what it draws adds its own reach. */
	memset(reach, 0, 4U * sizeof(*reach));
	for (index = 0; index < box->style->filter_count && box->style->filters != NULL; index++) {
		filter = &box->style->filters[index];
		shift_x = 0.0f;
		shift_y = 0.0f;
		if (filter->kind == CSS_FILTER_BLUR) {
			spread = 3.0f * filter->amount;
		} else if (filter->kind == CSS_FILTER_DROP_SHADOW) {
			spread = 3.0f * filter->blur;
			shift_x = filter->dx;
			shift_y = filter->dy;
		} else {
			continue;
		}
		if (spread - shift_x > 0.0f)
			reach[CSS_LEFT] += spread - shift_x;
		if (spread - shift_y > 0.0f)
			reach[CSS_TOP] += spread - shift_y;
		if (spread + shift_x > 0.0f)
			reach[CSS_RIGHT] += spread + shift_x;
		if (spread + shift_y > 0.0f)
			reach[CSS_BOTTOM] += spread + shift_y;
	}

	/* A reach past the limit (or not a number) stops there. */
	for (side = 0; side < 4; side++) {
		if (!(reach[side] < LAYOUT_COVER_REACH))
			reach[side] = LAYOUT_COVER_REACH;
		reach[side] = ceilf(reach[side]);
	}
}

/*
 * Gives the style of a foreignObject's box what its svg's picture makes of it: an absolute block with no margin,
 * padding or border, cut to its rectangle (or not, when its overflow is visible), scaled and moved by its one
 * function of transform about its top left; the sizes and the place are written by the layout of the svg (layout_svg_foreign_fit).
 */
void
layout_svg_foreign_style(
	struct css_style *style,
	struct layout_svg_fo *fo)
{
	int side;

	/* The lengths of the foreignObject's rectangle, taken before the width and height are set for the box. */
	fo->geometry[0] = style->svg_geometry[0];
	fo->geometry[1] = style->svg_geometry[1];
	fo->geometry[2] = style->width;
	fo->geometry[3] = style->height;
	fo->zoom = style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f;

	/* An absolute block, whose content is cut at its edges unless its overflow is visible and no cover masks it. */
	style->display = CSS_DISPLAY_BLOCK;
	style->position = CSS_POSITION_ABSOLUTE;
	style->float_side = CSS_FLOAT_NONE;
	if (fo->cover || style->overflow_x != CSS_OVERFLOW_VISIBLE || style->overflow_y != CSS_OVERFLOW_VISIBLE) {
		style->overflow_x = CSS_OVERFLOW_HIDDEN;
		style->overflow_y = CSS_OVERFLOW_HIDDEN;
	}
	style->box_sizing = CSS_BOX_SIZING_CONTENT;
	style->width.value = 0.0f;
	style->width.unit = CSS_UNIT_PX;
	style->width.offset = 0.0f;
	style->height = style->width;
	style->min_width.value = 0.0f;
	style->min_width.unit = CSS_UNIT_PX;
	style->min_width.offset = 0.0f;
	style->min_height = style->min_width;
	style->max_width.value = 0.0f;
	style->max_width.unit = CSS_UNIT_NONE;
	style->max_width.offset = 0.0f;
	style->max_height = style->max_width;
	for (side = 0; side < 4; side++) {
		style->margin[side] = style->width;
		style->padding[side] = style->width;
		style->offset[side].value = 0.0f;
		style->offset[side].unit = CSS_UNIT_AUTO;
		style->offset[side].offset = 0.0f;
		style->border_width[side] = 0.0f;
		style->border_width_cascaded[side] = 0.0f;
		style->border_style[side] = CSS_BORDER_NONE;
	}
	style->offset[CSS_LEFT] = style->width;
	style->offset[CSS_TOP] = style->width;
	style->z_index_auto = 1;
	style->z_index = 0;

	/*
	 * A covered box's url() clip path and mask are drawn into its cover, so it does not apply them again; its own
	 * basic shape stays its box's, and its own gradient or image mask gives way to the cover's.
	 */
	if (fo->cover) {
		style->clip_url = NULL;
		style->mask_image = NULL;
		style->mask_more = NULL;
	}

	/* One function of transform about the top left (identity until the layout of the svg gives its values). */
	style->transform_ops = &fo->op;
	style->transform_op_count = 1;
	style->transform_set = 1;
	style->transform_origin[0] = style->width;
	style->transform_origin[1] = style->width;
	style->transform_origin_z = 0.0f;
	style->transform_own = 0;
}

/*
 * Places a foreignObject's box in its svg's content box: the svg's viewBox (fitted by preserveAspectRatio, or the
 * zoom alone when it has none) and the transforms around it put its top left somewhere and scale and turn it; the
 * box is as big as the rectangle before that, so what is in it is drawn as big as the rectangle's user units make it.
 * svg is laid out: its size is known.
 */
int
layout_svg_foreign_fit(
	struct layout_tree *tree,
	const struct layout_box *svg,
	struct layout_box *box)
{
	struct layout_svg_fo *fo;
	const struct dom_element *element;
	struct css_style *own;
	struct css_transform_op *ops;
	struct svg_aspect aspect;
	const struct css_length *length;
	struct vec_rect view_box;
	struct vec_matrix view;
	struct vec_matrix local;
	struct vec_matrix whole;
	struct vec_matrix shift;
	struct vec_matrix grow;
	const struct layout_svg_fo_step *step;
	struct css_matrix transform;
	int has;
	struct vec_point point;
	struct wb_buffer buffer;
	const char *text;
	float zoom;
	float content_width;
	float content_height;
	float geometry[4];
	float viewport[4];
	float basis;
	float number[4];
	float left;
	float top;
	int have_view;
	int identity;
	int relative;
	int index;
	int error;

	/* The svg's content box in pixels, and the zoom a user unit is made larger by. */
	fo = box->svg_fo;
	zoom = svg->style->zoom_eff > 0.0f ? svg->style->zoom_eff : 1.0f;
	content_width = layout_to_px(svg->width);
	content_height = layout_to_px(svg->height);
	element = (const struct dom_element *)svg->node;

	/* The viewBox, fitted to the content box; without one a user unit is a pixel, made larger by the zoom. */
	have_view = 0;
	vec_matrix_identity(&view);
	viewport[0] = 0.0f;
	viewport[1] = 0.0f;
	viewport[2] = content_width / zoom;
	viewport[3] = content_height / zoom;
	wb_buffer_init(&buffer);
	text = foreign_attribute(element, "viewBox", &buffer);
	if (text != NULL && svg_parse_view_box(text, &view_box) == 0 &&
	    view_box.right - view_box.left > 0.0f && view_box.bottom - view_box.top > 0.0f) {
		aspect.align = SVG_ALIGN_XMID_YMID;
		aspect.slice = 0;
		wb_buffer_release(&buffer);
		wb_buffer_init(&buffer);
		text = foreign_attribute(element, "preserveAspectRatio", &buffer);
		if (text != NULL && svg_parse_aspect(text, &aspect) != 0) {
			aspect.align = SVG_ALIGN_XMID_YMID;
			aspect.slice = 0;
		}
		if (svg_view_box_transform(&view_box, &aspect, 0.0f, 0.0f, content_width, content_height, &view) == 0) {
			have_view = 1;
			viewport[2] = view_box.right - view_box.left;
			viewport[3] = view_box.bottom - view_box.top;
		}
	}
	wb_buffer_release(&buffer);
	if (!have_view) {
		vec_matrix_identity(&view);
		view.a = zoom;
		view.d = zoom;
	}

	/* The rectangle in user units (x and width are of the viewport's width, y and height of its height; auto is nothing). */
	for (index = 0; index < 4; index++) {
		length = &fo->geometry[index];
		basis = viewport[2 + index % 2];
		relative = css_length_relative(length);
		geometry[index] = 0.0f;
		if (length->unit == CSS_UNIT_PX || relative)
			geometry[index] = css_length_at(length, basis * fo->zoom) / fo->zoom;
	}
	if (geometry[2] < 0.0f)
		geometry[2] = 0.0f;
	if (geometry[3] < 0.0f)
		geometry[3] = 0.0f;

	/* The rectangle and the viewport are what a script's computed values are taken against. */
	memcpy(fo->rect, geometry, sizeof(fo->rect));
	fo->view[0] = viewport[2];
	fo->view[1] = viewport[3];

	/*
	 * The transforms from the innermost out (their percentages of the viewport, or of the rectangle for a transform-box
	 * that is the bounding box), then the viewBox's: where the top left goes, and the linear part the box is scaled and
	 * turned by.
	 */
	vec_matrix_identity(&whole);
	for (step = fo->step; step != NULL; step = step->outer) {
		has = css_transform_parts_matrix(&step->parts, step->own_box ? geometry : viewport, &transform);
		if (!has)
			continue;
		local.a = transform.a;
		local.b = transform.b;
		local.c = transform.c;
		local.d = transform.d;
		local.e = transform.e;
		local.f = transform.f;
		vec_matrix_multiply(&whole, &whole, &local);
	}

	/*
	 * A covered box's mask is drawn in the svg's user space: from there back through the transforms, past the
	 * rectangle's corner and by the zoom, to the pixels of the box (nothing is shown for one that cannot be undone).
	 */
	if (fo->cover) {
		error = vec_matrix_invert(&fo->cover_map, &whole);
		if (error != 0) {
			memset(&fo->cover_map, 0, sizeof(fo->cover_map));
		} else {
			vec_matrix_identity(&shift);
			shift.e = -geometry[0];
			shift.f = -geometry[1];
			vec_matrix_multiply(&fo->cover_map, &fo->cover_map, &shift);
			vec_matrix_identity(&grow);
			grow.a = zoom;
			grow.d = zoom;
			vec_matrix_multiply(&fo->cover_map, &fo->cover_map, &grow);
		}
	}
	vec_matrix_multiply(&whole, &whole, &view);
	point.x = geometry[0];
	point.y = geometry[1];
	point = vec_matrix_apply(&whole, point);
	if (!vec_matrix_valid(&whole) || !vec_point_valid(point)) {
		whole.a = zoom;
		whole.b = 0.0f;
		whole.c = 0.0f;
		whole.d = zoom;
		point.x = 0.0f;
		point.y = 0.0f;
		geometry[2] = 0.0f;
		geometry[3] = 0.0f;
	}

	/* The box is placed from the svg's padding box. */
	left = layout_to_px(svg->padding[CSS_LEFT]) + point.x;
	top = layout_to_px(svg->padding[CSS_TOP]) + point.y;

	/* Written into the box's own style: the sizes and the place, and the transform (none when it is the identity). */
	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;
	own->width.value = geometry[2] * zoom;
	own->height.value = geometry[3] * zoom;
	own->offset[CSS_LEFT].value = left;
	own->offset[CSS_TOP].value = top;
	number[0] = whole.a / zoom;
	number[1] = whole.b / zoom;
	number[2] = whole.c / zoom;
	number[3] = whole.d / zoom;
	identity = foreign_near(number[0], 1.0f) && foreign_near(number[1], 0.0f) &&
	    foreign_near(number[2], 0.0f) && foreign_near(number[3], 1.0f);
	own->transform_set = identity ? 0 : 1;
	own->transform_op_count = identity ? 0 : 1;

	/* The function is the box's own copy of the one the box was made with (box_new copies it), written in place. */
	if (own->transform_ops != NULL) {
		ops = (struct css_transform_op *)own->transform_ops;
		ops[0].kind = CSS_TRANSFORM_MATRIX;
		for (index = 0; index < 4; index++)
			ops[0].number[index] = number[index];
		ops[0].number[4] = 0.0f;
		ops[0].number[5] = 0.0f;
	}
	return 0;
}

/* Tells whether two numbers are the same but for rounding. */
static int
foreign_near(
	float value,
	float wanted)
{
	return value - wanted < 0.0001f && wanted - value < 0.0001f;
}

/* Reads an element's attribute as UTF-8 text in the buffer (the name is matched ignoring case); NULL when it has none. */
static const char *
foreign_attribute(
	const struct dom_element *element,
	const char *name,
	struct wb_buffer *buffer)
{
	size_t index;
	int error;

	for (index = 0; index < element->attribute_count; index++) {
		if (element->attributes[index].ns != DOM_NS_NONE)
			continue;
		if (!foreign_same_name(element->attributes[index].name, name))
			continue;
		error = vm_string_to_utf8(element->attributes[index].value, buffer);
		if (error != 0)
			return NULL;
		return wb_buffer_string(buffer);
	}
	return NULL;
}

/* Compares a string with an ASCII name ignoring case. */
static int
foreign_same_name(
	const struct vm_string *string,
	const char *name)
{
	size_t length;
	size_t index;
	uint16_t unit;
	char wanted;

	length = strlen(name);
	if (string->length != length)
		return 0;
	for (index = 0; index < length; index++) {
		unit = vm_string_at(string, index);
		wanted = name[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (wanted >= 'A' && wanted <= 'Z')
			wanted = (char)(wanted - 'A' + 'a');
		if (unit != (uint16_t)wanted)
			return 0;
	}
	return 1;
}

/* Tells whether the conditional processing attributes of an element hold. */
static int
foreign_holds(
	const struct dom_element *element)
{
	struct wb_buffer first;
	struct wb_buffer second;
	const char *extensions;
	const char *language;
	int holds;

	wb_buffer_init(&first);
	wb_buffer_init(&second);
	extensions = foreign_attribute(element, "requiredExtensions", &first);
	language = foreign_attribute(element, "systemLanguage", &second);
	holds = svg_conditions_hold(extensions, language);
	wb_buffer_release(&first);
	wb_buffer_release(&second);
	return holds;
}

/* Tells whether an svg's subtree has a foreignObject of the SVG namespace (the groups, links and switches are the ones that are looked into; too deep a tree says no). */
static int
foreign_exists(
	const struct dom_node *node,
	int depth)
{
	const struct dom_node *child;
	const struct dom_element *element;

	if (depth > FOREIGN_DEPTH_MAX)
		return 0;
	for (child = node->first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)child;
		if (element->ns != DOM_NS_SVG)
			continue;
		if (element->tag == DOM_TAG_FOREIGNOBJECT)
			return 1;
		if (foreign_exists(child, depth + 1))
			return 1;
	}
	return 0;
}
