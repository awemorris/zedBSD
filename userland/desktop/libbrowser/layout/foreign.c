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
 * svg's own opacity and filter do not reach them.  They are painted in the layer of the positioned boxes, so they
 * also come above the text of the page that follows the svg and overlaps it.  The svg cuts them at its content box
 * (the box's overflow is hidden once it has them).  A foreignObject's own overflow and transform properties are not
 * looked at: the box is cut to its rectangle and placed by the svg.  A foreignObject inside a nested <svg> is not
 * shown, nor is one whose display is contents.  Only the children of a <g>, an <a> and, of a <switch>, the first one
 * whose conditional processing attributes hold are looked at (the elements a picture does not draw, as <defs> and
 * <symbol>, are not).  A transform that scales the svg itself scales them with it, about its transform-origin.
 */

#include "layout/layout.h"
#include "layout/ahead.h"
#include "svg/svg-values.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How deep the groups of an svg are walked, and how many elements one svg's walk looks at. */
#define FOREIGN_DEPTH_MAX	64
#define FOREIGN_VISITS_MAX	20000

/* The root font size an rem of the svg's lengths is of (the initial one). */
#define FOREIGN_ROOT_FONT	16.0f

/* What the walk carries. */
struct foreign_run {
	struct layout_tree *tree;
	struct css_engine *css;
	struct layout_box *box;
	int visits;
};

static int foreign_children(struct foreign_run *run, const struct dom_node *node, const struct css_style *style, const struct vec_matrix *group, int depth, int first_only);
static int foreign_visit(struct foreign_run *run, struct dom_element *element, const struct css_style *parent, const struct vec_matrix *group, int depth);
static int foreign_make(struct foreign_run *run, struct dom_element *element, const struct css_style *parent, const struct vec_matrix *matrix, int depth);
static const char *foreign_attribute(const struct dom_element *element, const char *name, struct wb_buffer *buffer);
static int foreign_same_name(const struct vm_string *string, const char *name);
static int foreign_holds(const struct dom_element *element);
static void foreign_length(const struct dom_element *element, const char *name, float *value, unsigned char *unit);
static int foreign_near(float value, float wanted);
static int foreign_exists(const struct dom_node *node, int depth);
static float foreign_origin(const struct css_length *length, float whole);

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
	struct vec_matrix group;
	int error;

	/* Nothing is walked when the document has no foreignObject, nor when the svg has none under it. */
	if (!element->node.document->svg_foreign_seen || !foreign_exists(&element->node, 0))
		return 0;

	/* The walk starts at the svg with no transform between it and its children. */
	run.tree = tree;
	run.css = css;
	run.box = box;
	run.visits = 0;
	vec_matrix_identity(&group);
	error = foreign_children(&run, &element->node, style, &group, depth + 1, 0);
	return error;
}

/* Walks the children of a group (or the svg): each one that is a group, a switch's choice or a foreignObject. */
static int
foreign_children(
	struct foreign_run *run,
	const struct dom_node *node,
	const struct css_style *style,
	const struct vec_matrix *group,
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
			return foreign_visit(run, element, style, group, depth);
		}
		error = foreign_visit(run, element, style, group, depth);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Looks at one element: a group, a link or a switch is walked into with its transform, a foreignObject is made a box. */
static int
foreign_visit(
	struct foreign_run *run,
	struct dom_element *element,
	const struct css_style *parent,
	const struct vec_matrix *group,
	int depth)
{
	struct css_style *own;
	struct vec_matrix local;
	struct vec_matrix next;
	struct wb_buffer buffer;
	const char *text;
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

	/* Its transform attribute: an invalid one is ignored. */
	vec_matrix_identity(&local);
	wb_buffer_init(&buffer);
	text = foreign_attribute(element, "transform", &buffer);
	if (text != NULL && svg_parse_transform(text, &local) != 0)
		vec_matrix_identity(&local);
	wb_buffer_release(&buffer);
	vec_matrix_multiply(&next, &local, group);

	/* A foreignObject has its box. */
	if (is_foreign) {
		free(own);
		return foreign_make(run, element, parent, &next, depth);
	}

	/* A group, a link or a switch: the children go on with the matrix. */
	error = foreign_children(run, &element->node, own, &next, depth + 1, is_switch);
	free(own);
	return error;
}

/* Makes the box of a foreignObject under the svg's: its geometry and matrix kept for the layout of the svg, its HTML built as any. */
static int
foreign_make(
	struct foreign_run *run,
	struct dom_element *element,
	const struct css_style *parent,
	const struct vec_matrix *matrix,
	int depth)
{
	struct layout_svg_fo *fo;
	struct layout_box *before;
	int error;

	/* The geometry as written, and the matrix of the groups. */
	fo = wb_arena_zalloc(&run->tree->arena, sizeof(*fo));
	if (fo == NULL)
		return ENOMEM;
	foreign_length(element, "x", &fo->value[0], &fo->unit[0]);
	foreign_length(element, "y", &fo->value[1], &fo->unit[1]);
	foreign_length(element, "width", &fo->value[2], &fo->unit[2]);
	foreign_length(element, "height", &fo->value[3], &fo->unit[3]);
	fo->matrix[0] = matrix->a;
	fo->matrix[1] = matrix->b;
	fo->matrix[2] = matrix->c;
	fo->matrix[3] = matrix->d;
	fo->matrix[4] = matrix->e;
	fo->matrix[5] = matrix->f;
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

/*
 * Gives the style of a foreignObject's box what its svg's picture makes of it: an absolute block with no margin,
 * padding or border, cut to its rectangle, scaled and moved by its one function of transform about its top left;
 * the sizes and the place are written by the layout of the svg (layout_svg_foreign_fit).
 */
void
layout_svg_foreign_style(
	struct css_style *style,
	struct layout_svg_fo *fo)
{
	int side;

	/* The font size the lengths of the foreignObject's rectangle are of, in user units. */
	fo->font_size = style->font_size;
	if (style->zoom_eff > 0.0f)
		fo->font_size = style->font_size / style->zoom_eff;

	/* An absolute block, whose content is cut at its edges (an svg's rule for the element). */
	style->display = CSS_DISPLAY_BLOCK;
	style->position = CSS_POSITION_ABSOLUTE;
	style->float_side = CSS_FLOAT_NONE;
	style->overflow_x = CSS_OVERFLOW_HIDDEN;
	style->overflow_y = CSS_OVERFLOW_HIDDEN;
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
 * zoom alone when it has none) and the groups' matrix put its top left somewhere and scale and turn it; the box is as
 * big as the rectangle before that, so what is in it is drawn as big as the rectangle's user units make it.  svg is
 * laid out: its size is known.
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
	struct css_matrix plain;
	struct svg_context context;
	struct svg_length length;
	struct svg_aspect aspect;
	struct vec_rect view_box;
	struct vec_matrix view;
	struct vec_matrix group;
	struct vec_matrix whole;
	struct vec_point point;
	struct wb_buffer buffer;
	const char *text;
	float zoom;
	float content_width;
	float content_height;
	float geometry[4];
	float number[4];
	float scale_x;
	float scale_y;
	float border_left;
	float border_top;
	float frame_width;
	float frame_height;
	float origin_x;
	float origin_y;
	float left;
	float top;
	int have_view;
	int identity;
	int index;

	/* The svg's content box in pixels, and the zoom a user unit is made larger by. */
	fo = box->svg_fo;
	zoom = svg->style->zoom_eff > 0.0f ? svg->style->zoom_eff : 1.0f;
	content_width = layout_to_px(svg->width);
	content_height = layout_to_px(svg->height);
	element = (const struct dom_element *)svg->node;

	/* The viewBox, fitted to the content box; without one a user unit is a pixel, made larger by the zoom. */
	have_view = 0;
	vec_matrix_identity(&view);
	context.viewport_width = content_width / zoom;
	context.viewport_height = content_height / zoom;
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
			context.viewport_width = view_box.right - view_box.left;
			context.viewport_height = view_box.bottom - view_box.top;
		}
	}
	wb_buffer_release(&buffer);
	if (!have_view) {
		vec_matrix_identity(&view);
		view.a = zoom;
		view.d = zoom;
	}

	/* The rectangle in user units. */
	context.font_size = fo->font_size;
	context.root_font_size = FOREIGN_ROOT_FONT;
	for (index = 0; index < 4; index++) {
		length.value = fo->value[index];
		length.unit = (enum svg_unit)fo->unit[index];
		geometry[index] = svg_length_resolve(&length, index % 2 == 0 ? SVG_AXIS_X : SVG_AXIS_Y, &context);
	}
	if (geometry[2] < 0.0f)
		geometry[2] = 0.0f;
	if (geometry[3] < 0.0f)
		geometry[3] = 0.0f;

	/* The groups' matrix, then the viewBox's: where the top left goes, and the linear part the box is scaled and turned by. */
	group.a = fo->matrix[0];
	group.b = fo->matrix[1];
	group.c = fo->matrix[2];
	group.d = fo->matrix[3];
	group.e = fo->matrix[4];
	group.f = fo->matrix[5];
	vec_matrix_multiply(&whole, &group, &view);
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

	/* A transform that scales the svg scales what is in it too, about its transform-origin (the layout scales the svg's box as it does a box with nothing inside). */
	scale_x = 1.0f;
	scale_y = 1.0f;
	css_transform_own_matrix(svg->style, 0.0f, 0.0f, &plain);
	if (css_matrix_is_scale(&plain) && plain.a >= 0.0f && plain.d >= 0.0f) {
		scale_x = plain.a;
		scale_y = plain.d;
	}
	if (scale_x != 1.0f || scale_y != 1.0f) {
		border_left = layout_to_px(svg->border[CSS_LEFT]);
		border_top = layout_to_px(svg->border[CSS_TOP]);
		frame_width = border_left + layout_to_px(svg->padding[CSS_LEFT] + svg->width + svg->padding[CSS_RIGHT] + svg->border[CSS_RIGHT]);
		frame_height = border_top + layout_to_px(svg->padding[CSS_TOP] + svg->height + svg->padding[CSS_BOTTOM] + svg->border[CSS_BOTTOM]);
		origin_x = foreign_origin(&svg->style->transform_origin[0], frame_width);
		origin_y = foreign_origin(&svg->style->transform_origin[1], frame_height);
		left = origin_x + (border_left + left - origin_x) * scale_x - border_left;
		top = origin_y + (border_top + top - origin_y) * scale_y - border_top;
	}

	/* Written into the box's own style: the sizes and the place, and the transform (none when it is the identity). */
	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;
	own->width.value = geometry[2] * zoom;
	own->height.value = geometry[3] * zoom;
	own->offset[CSS_LEFT].value = left;
	own->offset[CSS_TOP].value = top;
	number[0] = whole.a / zoom * scale_x;
	number[1] = whole.b / zoom * scale_y;
	number[2] = whole.c / zoom * scale_x;
	number[3] = whole.d / zoom * scale_y;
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

/* Reads a length attribute as written (a bare number, in user units, when it is absent or not a length). */
static void
foreign_length(
	const struct dom_element *element,
	const char *name,
	float *value,
	unsigned char *unit)
{
	struct wb_buffer buffer;
	struct svg_length length;
	const char *text;

	*value = 0.0f;
	*unit = (unsigned char)SVG_UNIT_NUMBER;
	wb_buffer_init(&buffer);
	text = foreign_attribute(element, name, &buffer);
	if (text != NULL && svg_parse_length(text, &length) == 0) {
		*value = length.value;
		*unit = (unsigned char)length.unit;
	}
	wb_buffer_release(&buffer);
}

/* Resolves a transform-origin coordinate of the svg's border box: pixels, or a share of its size. */
static float
foreign_origin(
	const struct css_length *length,
	float whole)
{
	if (length->unit == CSS_UNIT_PX)
		return length->value;
	if (length->unit == CSS_UNIT_PERCENT)
		return whole * length->value / 100.0f + length->offset;
	return 0.0f;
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
