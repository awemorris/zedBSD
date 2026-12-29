/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The measuring of SVG shapes for script (SVG 2 §9.6.1 and §10): the path
 * of a shape element is built from its geometry properties, or from its
 * attributes when it is in no document, cut into straight lines, and
 * measured along them.  A point is tested against those lines, in the
 * element's own coordinates.
 */

#include "bind/svg-measure.h"
#include "bind/svg-reflect.h"
#include "css/css.h"
#include "svg/svg-pathdata.h"
#include "svg/svg-shape.h"
#include "svg/svg-values.h"
#include "vector/vec-stroke.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* How many parts of the longest side of a path the lines may be off by, and the most they may be off by at all. */
#define SVG_MEASURE_TOLERANCE_PARTS	10000.0f
#define SVG_MEASURE_TOLERANCE_MAX	0.01f

/* The lengths that place a shape: css_style's svg_geometry in its order, then its width and height. */
enum svg_measure_geometry {
	SVG_MEASURE_X,
	SVG_MEASURE_Y,
	SVG_MEASURE_CX,
	SVG_MEASURE_CY,
	SVG_MEASURE_R,
	SVG_MEASURE_RX,
	SVG_MEASURE_RY,
	SVG_MEASURE_WIDTH,
	SVG_MEASURE_HEIGHT
};

static int svg_measure_this(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int svg_measure_hit(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, const char *refused, int stroked, vm_value *result);
static int svg_measure_point(struct vm_realm *realm, const char *refused, const vm_value *args, unsigned count, double *x, double *y);
static int svg_measure_member(struct vm_realm *realm, vm_value dictionary, const char *name, double *number);
static int svg_measure_shown(struct dom_element *element, struct css_style *style, int *shown);
static struct dom_node *svg_measure_above(const struct dom_node *node);
static int svg_measure_covers(const struct vec_lines *lines, float x, float y, int evenodd);
static int svg_measure_stroke(struct vm_realm *realm, struct dom_element *element, const struct css_style *style, const struct vec_path *path, const struct vec_lines *lines, struct vec_lines *pieces);
static float svg_measure_stroke_length(const struct css_length *length, float zoom, float percent);
static int svg_measure_dash_scale(struct dom_element *element, const struct vec_lines *lines, float *scale);
static int svg_measure_tolerance(const struct vec_path *path, float *tolerance);
static int svg_measure_shape(struct vm_realm *realm, vm_value this_value, struct vec_path *path, struct vec_lines *lines);
static int svg_measure_text(struct dom_element *element, const char *attribute, struct wb_buffer *text, int *present);
static int svg_measure_data(struct dom_element *element, struct vec_path *path);
static int svg_measure_points(struct dom_element *element, int closed, struct vec_path *path);
static int svg_measure_line(struct vm_realm *realm, struct dom_element *element, struct vec_path *path);
static int svg_measure_box(struct vm_realm *realm, struct dom_element *element, struct vec_path *path);
static int svg_measure_rect(struct vm_realm *realm, struct dom_element *element, const struct css_style *style, struct vec_path *path);
static int svg_measure_circle(struct vm_realm *realm, struct dom_element *element, const struct css_style *style, struct vec_path *path);
static int svg_measure_ellipse(struct vm_realm *realm, struct dom_element *element, const struct css_style *style, struct vec_path *path);
static int svg_measure_length(struct vm_realm *realm, struct dom_element *element, const struct css_style *style, enum svg_measure_geometry which, const char *name, double *value, int *automatic);
static double svg_measure_total(const struct vec_lines *lines);
static void svg_measure_at(const struct vec_lines *lines, double distance, struct vec_point *point);

/*
 * Appends the path of a shape element in its user space to path, which is
 * empty.  A path too large to hold is measured as nothing, as it is drawn
 * as nothing.
 */
int
bind_svg_measure_path(
	struct vm_realm *realm,
	struct dom_element *element,
	struct vec_path *path)
{
	int is_path;
	int is_line;
	int is_polyline;
	int is_polygon;
	int error;

	/* The element's name picks how its path is made. */
	is_path = vm_string_equal_ascii(element->local_name, "path");
	is_line = vm_string_equal_ascii(element->local_name, "line");
	is_polyline = vm_string_equal_ascii(element->local_name, "polyline");
	is_polygon = vm_string_equal_ascii(element->local_name, "polygon");
	if (is_path)
		error = svg_measure_data(element, path);
	else if (is_line)
		error = svg_measure_line(realm, element, path);
	else if (is_polyline || is_polygon)
		error = svg_measure_points(element, is_polygon, path);
	else
		error = svg_measure_box(realm, element, path);
	if (error != 0 && error != EINVAL && error != ENOBUFS)
		return error;

	/* Only running out of memory is an error of the builder's: others leave no path. */
	error = vec_path_error(path);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		vec_path_reset(path);

	/* Succeeded: the path, or none. */
	return 0;
}

/*
 * Gives the path as lines within a ten thousandth of its longest side, and
 * no worse than the largest tolerance, so that lengths are right however
 * large or small the shape is.  A path of more lines than can be held is
 * measured as nothing, as a path too large is.
 */
int
bind_svg_measure_lines(
	const struct vec_path *path,
	struct vec_lines *lines)
{
	struct vec_path_view view;
	float tolerance;
	int error;

	/* An empty path has no lines. */
	vec_path_view_of(path, &view);
	if (view.verb_count == 0)
		return 0;

	/* The tolerance for the path's size. */
	error = svg_measure_tolerance(path, &tolerance);
	if (error != 0)
		return error;

	/* The curves cut into straight lines; too many leave none. */
	error = vec_flatten(&view, NULL, tolerance, lines);
	if (error != 0 && error != ENOBUFS)
		return error;

	/* Succeeded: the lines. */
	return 0;
}

/* The getter of SVGGeometryElement's pathLength, an SVGAnimatedNumber of the pathLength attribute. */
int
bind_svg_path_length_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct svg_reflect_request request;
	struct svg_reflect *state;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A shape element. */
	element = NULL;
	error = svg_measure_this(realm, this_value, &element);
	if (error != 0)
		return error;

	/* Its record of the attribute, as a number that reads as 0 when missing. */
	request.attribute = "pathLength";
	request.keywords = NULL;
	request.fallback = 0;
	request.fallback_unit = 0;
	request.percentage = 0;
	request.kind = SVG_REFLECT_NUMBER;
	state = NULL;
	error = bind_svg_reflect_state(element, &request, realm, &state);
	if (error != 0)
		return error;

	/* Succeeded: the same object every time. */
	*result = vm_value_cell(state->animated);
	return 0;
}

/* getTotalLength(): the length of the shape's path in user units. */
int
bind_svg_get_total_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vec_path path;
	struct vec_lines lines;
	double total;
	size_t mark;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The element stays alive while its style is computed. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	vec_path_init(&path);
	vec_lines_init(&lines);

	/* The path's lines, and the sum of their lengths. */
	error = svg_measure_shape(realm, this_value, &path, &lines);
	if (error == 0) {
		total = svg_measure_total(&lines);
		*result = vm_value_number((float)total);
	}

	vec_lines_release(&lines);
	vec_path_release(&path);
	return vm_pin_return(realm->heap, mark, error);
}

/* getPointAtLength(distance): the SVGPoint that far along the shape's path. */
int
bind_svg_get_point_at_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	struct vec_path path;
	struct vec_lines lines;
	struct vec_point point;
	vm_value numbers[2];
	double distance;
	int finite;
	size_t mark;
	int error;

	/* The receiver, then the argument, are checked before the path is made. */
	element = NULL;
	error = svg_measure_this(realm, this_value, &element);
	if (error != 0)
		return error;
	if (count < 1) {
		error = vm_throw_type_error(realm,
		    "Failed to execute 'getPointAtLength' on 'SVGGeometryElement': 1 argument required, but only 0 present.");
		return error;
	}

	/* The element stays alive while the argument's conversion runs a page's script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	vec_path_init(&path);
	vec_lines_init(&lines);

	/* A WebIDL float, which cannot be infinite or NaN. */
	distance = 0;
	error = vm_to_number(realm, args[0], &distance);
	if (error == 0) {
		finite = isfinite(distance);
		if (!finite || distance > FLT_MAX || distance < -FLT_MAX)
			error = vm_throw_type_error(realm,
			    "Failed to execute 'getPointAtLength' on 'SVGGeometryElement': The provided float value is non-finite.");
	}

	/* The path's lines, which an empty path has none of. */
	if (error == 0)
		error = svg_measure_shape(realm, this_value, &path, &lines);
	if (error == 0 && lines.contour_count == 0)
		error = bind_throw_dom(realm, "InvalidStateError",
		    "Failed to execute 'getPointAtLength' on 'SVGGeometryElement': The element's path is empty.");

	/* The point that far along, from the start for a negative distance. */
	if (error == 0) {
		distance = (float)distance;
		if (distance < 0)
			distance = 0;
		svg_measure_at(&lines, distance, &point);
		numbers[0] = vm_value_number(point.x);
		numbers[1] = vm_value_number(point.y);
		error = bind_surface_group_call(realm, "SVGPoint", "makePoint", numbers, 2U, result);
	}

	vec_lines_release(&lines);
	vec_path_release(&path);
	return vm_pin_return(realm->heap, mark, error);
}

/* isPointInFill(point): whether the point is inside the shape, every subpath closed. */
int
bind_svg_is_point_in_fill(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	error = svg_measure_hit(realm, this_value, args, count,
	    "Failed to execute 'isPointInFill' on 'SVGGeometryElement': The provided value is not of type 'DOMPointInit'.",
	    0, result);
	return error;
}

/* isPointInStroke(point): whether the point is inside the shape's stroke, as wide, capped, joined and dashed as it is. */
int
bind_svg_is_point_in_stroke(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	error = svg_measure_hit(realm, this_value, args, count,
	    "Failed to execute 'isPointInStroke' on 'SVGGeometryElement': The provided value is not of type 'DOMPointInit'.",
	    1, result);
	return error;
}

/* Finds the SVG shape element a member is used on, throwing a TypeError otherwise. */
static int
svg_measure_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element)
{
	struct dom_node *node;
	struct dom_element *found;
	struct wb_buffer name;
	const char *text;
	int shape;
	int error;

	/* The node, which must be an SVG element. */
	node = NULL;
	error = bind_this_node(realm, this_value, &node);
	if (error != 0)
		return error;
	if (node->type != DOM_ELEMENT) {
		error = bind_throw_illegal(realm);
		return error;
	}
	found = (struct dom_element *)node;
	if (found->ns != DOM_NS_SVG) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* A shape, by its local name. */
	wb_buffer_init(&name);
	error = vm_string_to_utf8(found->local_name, &name);
	shape = 0;
	if (error == 0) {
		text = wb_buffer_string(&name);
		shape = svg_shape_is(text);
	}
	wb_buffer_release(&name);
	if (error != 0)
		return error;
	if (!shape) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Succeeded: the element. */
	*element = found;
	return 0;
}

/* Gives the path and the lines of the shape a member is used on. */
static int
svg_measure_shape(
	struct vm_realm *realm,
	vm_value this_value,
	struct vec_path *path,
	struct vec_lines *lines)
{
	struct dom_element *element;
	int error;

	/* The shape element. */
	element = NULL;
	error = svg_measure_this(realm, this_value, &element);
	if (error != 0)
		return error;

	/* Its path, then the path as straight lines. */
	error = bind_svg_measure_path(realm, element, path);
	if (error != 0)
		return error;
	error = bind_svg_measure_lines(path, lines);
	if (error != 0)
		return error;

	/* Succeeded: the lines of the path. */
	return 0;
}

/*
 * Answers isPointInFill (stroked 0) or isPointInStroke (stroked 1) for the
 * point its argument names: false for a point that is not finite, or for an
 * element that is not shown.  refused is the TypeError's message for an
 * argument that is no point.
 */
static int
svg_measure_hit(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	const char *refused,
	int stroked,
	vm_value *result)
{
	struct dom_element *element;
	struct css_style *style;
	struct vec_path path;
	struct vec_lines lines;
	struct vec_lines pieces;
	double x;
	double y;
	int finite;
	int shown;
	int inside;
	size_t mark;
	int error;

	/* The receiver is checked before the argument is read. */
	element = NULL;
	error = svg_measure_this(realm, this_value, &element);
	if (error != 0)
		return error;

	/* The element stays alive while the argument's getters run a page's script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	vec_path_init(&path);
	vec_lines_init(&lines);
	vec_lines_init(&pieces);
	style = NULL;
	inside = 0;
	x = 0;
	y = 0;

	/* The point, which is nowhere when a coordinate is not a finite float. */
	error = svg_measure_point(realm, refused, args, count, &x, &y);
	finite = isfinite(x) && isfinite(y) && x <= FLT_MAX && x >= -FLT_MAX && y <= FLT_MAX && y >= -FLT_MAX;

	/* The element again, after the script, and its computed style. */
	if (error == 0 && finite)
		error = svg_measure_this(realm, this_value, &element);
	if (error == 0 && finite) {
		style = malloc(sizeof(*style));
		if (style == NULL)
			error = ENOMEM;
	}
	shown = 0;
	if (error == 0 && finite)
		error = svg_measure_shown(element, style, &shown);

	/* The lines of the path, and whether they, or their stroke's pieces, cover the point. */
	if (error == 0 && shown)
		error = svg_measure_shape(realm, this_value, &path, &lines);
	if (error == 0 && shown && stroked) {
		error = svg_measure_stroke(realm, element, style, &path, &lines, &pieces);
		if (error == 0)
			inside = svg_measure_covers(&pieces, (float)x, (float)y, 0);
	} else if (error == 0 && shown) {
		inside = svg_measure_covers(&lines, (float)x, (float)y, style->fill_rule != 0);
	}
	if (error == 0)
		*result = vm_value_boolean(inside);

	free(style);
	vec_lines_release(&pieces);
	vec_lines_release(&lines);
	vec_path_release(&path);
	return vm_pin_return(realm->heap, mark, error);
}

/*
 * Gives the point a DOMPointInit argument names: its x and y, 0 for one that
 * is missing, and (0, 0) with no argument, undefined or null.
 */
static int
svg_measure_point(
	struct vm_realm *realm,
	const char *refused,
	const vm_value *args,
	unsigned count,
	double *x,
	double *y)
{
	vm_value given;
	int is_object;
	size_t mark;
	int error;

	/* Nothing given is the origin. */
	*x = 0;
	*y = 0;
	if (count == 0 || args[0] == VM_VALUE_UNDEFINED || args[0] == VM_VALUE_NULL)
		return 0;

	/* Only an object is a dictionary. */
	is_object = vm_value_is_object(args[0]);
	if (!is_object) {
		error = vm_throw_type_error(realm, refused);
		return error;
	}

	/* The object is kept, as its getters run a page's script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &given);
	given = args[0];

	/* Its x, then its y. */
	error = svg_measure_member(realm, given, "x", x);
	if (error == 0)
		error = svg_measure_member(realm, given, "y", y);

	return vm_pin_return(realm->heap, mark, error);
}

/* Gives a dictionary's member as a number; number is unchanged when it is missing. */
static int
svg_measure_member(
	struct vm_realm *realm,
	vm_value dictionary,
	const char *name,
	double *number)
{
	vm_value value;
	int present;
	size_t mark;
	int error;

	/* The member, kept while its conversion to a number runs a page's script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	present = 0;
	error = bind_get_option(realm, dictionary, name, &present, &value);
	if (error == 0 && present)
		error = vm_to_number(realm, value, number);

	return vm_pin_return(realm->heap, mark, error);
}

/*
 * Tells in *shown whether the element is in a document a window shows, and
 * neither it nor an element around it is display: none; style is left as the
 * element's computed style.
 */
static int
svg_measure_shown(
	struct dom_element *element,
	struct css_style *style,
	int *shown)
{
	struct bind_window *window;
	struct css_style *around;
	struct dom_node *node;
	int connected;
	int hidden;
	int error;

	/* An element in no shown document is not shown. */
	*shown = 0;
	connected = dom_is_connected(&element->node);
	window = element->node.document->view;
	if (!connected || window == NULL)
		return 0;

	/* Its own style. */
	error = bind_svg_computed_style(window, element, style);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	if (style->display == CSS_DISPLAY_NONE)
		return 0;

	/* The elements around it, out to the document, through shadow hosts. */
	around = malloc(sizeof(*around));
	if (around == NULL)
		return ENOMEM;
	hidden = 0;
	for (node = svg_measure_above(&element->node); node != NULL && !hidden; node = svg_measure_above(node)) {
		if (node->type != DOM_ELEMENT)
			continue;
		error = bind_svg_computed_style(window, (struct dom_element *)node, around);
		if (error != 0)
			break;
		hidden = around->display == CSS_DISPLAY_NONE;
	}
	free(around);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: shown unless something around it is not. */
	*shown = !hidden;
	return 0;
}

/* Gives the node around a node: its parent, or a shadow root's host; NULL at the top. */
static struct dom_node *
svg_measure_above(
	const struct dom_node *node)
{
	struct dom_shadow_root *shadow;

	/* The parent in the node's own tree. */
	if (node->parent != NULL)
		return node->parent;

	/* A shadow root's tree is inside its host. */
	shadow = dom_shadow_of(node);
	if (shadow != NULL)
		return &shadow->host->node;

	/* Succeeded: nothing is around the node. */
	return NULL;
}

/*
 * Tells whether the lines, every contour closed, cover a point, by the
 * even-odd rule or the nonzero one.
 */
static int
svg_measure_covers(
	const struct vec_lines *lines,
	float x,
	float y,
	int evenodd)
{
	const struct vec_contour *contour;
	const struct vec_vertex *from;
	const struct vec_vertex *to;
	float crossing;
	int winding;
	int crossings;
	size_t index;
	size_t edge;

	/* Every edge, the last of a contour back to its first. */
	winding = 0;
	crossings = 0;
	for (index = 0; index < lines->contour_count; index++) {
		contour = &lines->contours[index];
		for (edge = 0; edge < contour->count; edge++) {
			from = &lines->vertices[contour->first + edge];
			to = &lines->vertices[contour->first + (edge + 1) % contour->count];

			/* An edge that crosses the point's row right of it counts, by its direction. */
			if ((from->y <= y) == (to->y <= y))
				continue;
			crossing = from->x + (y - from->y) * (to->x - from->x) / (to->y - from->y);
			if (crossing <= x)
				continue;
			crossings++;
			if (to->y > from->y)
				winding++;
			else
				winding--;
		}
	}

	/* Succeeded: an odd number of crossings, or a winding number that is not 0. */
	if (evenodd)
		return (crossings & 1) != 0;
	return winding != 0;
}

/*
 * Makes the shape of the stroke the element's computed style draws along the
 * lines of its path in pieces, which is empty; it stays empty when the stroke
 * has no width.
 */
static int
svg_measure_stroke(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct css_style *style,
	const struct vec_path *path,
	const struct vec_lines *lines,
	struct vec_lines *pieces)
{
	struct vec_stroke_style stroke;
	float dashes[VEC_DASHES_MAX];
	double one;
	float percent;
	float zoom;
	float total;
	size_t index;
	size_t limit;
	int error;

	/* A path of no lines has no stroke. */
	if (lines->contour_count == 0)
		return 0;

	/* What one percent is, of the viewport's normalized diagonal; the computed lengths are under the zoom. */
	one = 0;
	error = bind_svg_length_basis(realm, element, "stroke-width", SVG_LENGTH_BASIS_VIEWPORT, &one);
	if (error != 0)
		return error;
	percent = (float)one;
	zoom = style->zoom_eff;
	if (!(zoom > 0.0f))
		zoom = 1.0f;

	/* The width: a stroke of none covers nothing. */
	memset(&stroke, 0, sizeof(stroke));
	stroke.width = svg_measure_stroke_length(&style->stroke_width, zoom, percent);
	if (!(stroke.width > 0.0f) || !isfinite(stroke.width))
		return 0;

	/* The ends of the open lines and the dashes. */
	stroke.cap = VEC_CAP_BUTT;
	if (style->stroke_linecap == 1)
		stroke.cap = VEC_CAP_ROUND;
	else if (style->stroke_linecap == 2)
		stroke.cap = VEC_CAP_SQUARE;

	/* The corners. */
	stroke.join = VEC_JOIN_MITER;
	if (style->stroke_linejoin == 1)
		stroke.join = VEC_JOIN_ROUND;
	else if (style->stroke_linejoin == 2)
		stroke.join = VEC_JOIN_BEVEL;

	/* The miter limit, at least 1 and finite. */
	stroke.miter_limit = style->stroke_miterlimit;
	if (!(stroke.miter_limit >= 1.0f))
		stroke.miter_limit = 1.0f;
	if (stroke.miter_limit > FLT_MAX)
		stroke.miter_limit = FLT_MAX;

	/* The dashes; a pattern of no length, or of one a float does not hold, is none. */
	limit = style->stroke_dash_count;
	if (style->stroke_dashes == NULL)
		limit = 0;
	if (limit > VEC_DASHES_MAX)
		limit = VEC_DASHES_MAX;
	total = 0.0f;
	for (index = 0; index < limit; index++) {
		dashes[index] = svg_measure_stroke_length(&style->stroke_dashes[index], zoom, percent);
		total += dashes[index];
	}
	if (total > 0.0f && isfinite(total)) {
		stroke.dashes = dashes;
		stroke.dash_count = limit;
	}
	stroke.dash_offset = svg_measure_stroke_length(&style->stroke_dashoffset, zoom, percent);
	if (!isfinite(stroke.dash_offset))
		stroke.dash_offset = 0.0f;

	/* A pathLength tells the dashes in the author's lengths; the arcs are as close as the lines. */
	error = svg_measure_dash_scale(element, lines, &stroke.dash_scale);
	if (error != 0)
		return error;
	error = svg_measure_tolerance(path, &stroke.tolerance);
	if (error != 0)
		return error;

	/* The stroke's shape; one too large to hold covers nothing, as it is not drawn. */
	error = vec_stroke(lines, &stroke, NULL, pieces);
	if (error == ENOMEM)
		return ENOMEM;

	/* Succeeded: the pieces, or none. */
	return 0;
}

/* Gives a computed length of a stroke in user units; percent is what one percent is. */
static float
svg_measure_stroke_length(
	const struct css_length *length,
	float zoom,
	float percent)
{
	/* Pixels are under the zoom; a percentage is of the viewport. */
	if (length->unit == CSS_UNIT_PX)
		return length->value / zoom;
	if (length->unit == CSS_UNIT_PERCENT)
		return length->value * percent;

	/* Succeeded: no other unit is a stroke's length. */
	return 0.0f;
}

/*
 * Gives the factor from the dash lengths the author wrote to the path's own:
 * the path's length over a positive pathLength, else 1.
 */
static int
svg_measure_dash_scale(
	struct dom_element *element,
	const struct vec_lines *lines,
	float *scale)
{
	struct wb_buffer text;
	const char *data;
	double total;
	float authored;
	float ratio;
	size_t count;
	int present;
	int error;

	/* The one number of the pathLength attribute. */
	*scale = 1.0f;
	wb_buffer_init(&text);
	present = 0;
	count = 0;
	authored = 0.0f;
	error = svg_measure_text(element, "pathLength", &text, &present);
	if (error == 0 && present) {
		data = wb_buffer_string(&text);
		error = svg_parse_numbers(data, &authored, 1U, &count);
		if (error == EINVAL || error == ENOBUFS) {
			count = 0;
			error = 0;
		}
	}
	wb_buffer_release(&text);
	if (error != 0)
		return error;
	if (count != 1 || !(authored > 0.0f))
		return 0;

	/* The path's length in the author's units. */
	total = svg_measure_total(lines);
	ratio = (float)(total / authored);
	if (ratio > 0.0f && isfinite(ratio))
		*scale = ratio;

	/* Succeeded: the factor. */
	return 0;
}

/*
 * Gives the distance the lines of a path, which has points, may be off by: a
 * ten thousandth of its longest side, and no more than the largest.
 */
static int
svg_measure_tolerance(
	const struct vec_path *path,
	float *tolerance)
{
	struct vec_path_view view;
	struct vec_rect bounds;
	float extent;
	float height;
	int error;

	/* The longest side of the path's bounds. */
	vec_path_view_of(path, &view);
	error = vec_path_bounds(&view, &bounds);
	if (error != 0)
		return error;
	extent = bounds.right - bounds.left;
	height = bounds.bottom - bounds.top;
	if (height > extent)
		extent = height;

	/* A part of it, within the limits. */
	*tolerance = extent / SVG_MEASURE_TOLERANCE_PARTS;
	if (*tolerance < VEC_TOLERANCE_MIN)
		*tolerance = VEC_TOLERANCE_MIN;
	if (*tolerance > SVG_MEASURE_TOLERANCE_MAX)
		*tolerance = SVG_MEASURE_TOLERANCE_MAX;

	/* Succeeded: the tolerance. */
	return 0;
}

/* Appends an attribute's text as UTF-8 to text, which is empty; *present is 0 when the element has no such attribute. */
static int
svg_measure_text(
	struct dom_element *element,
	const char *attribute,
	struct wb_buffer *text,
	int *present)
{
	const struct vm_string *value;
	int error;

	/* The attribute's text, read right before it is used. */
	*present = 0;
	value = dom_attribute_ascii(element, attribute);
	if (value == NULL)
		return 0;
	error = vm_string_to_utf8(value, text);
	if (error != 0)
		return error;

	/* Succeeded: the text. */
	*present = 1;
	return 0;
}

/* Appends the path the d attribute's data gives, up to the data's first error. */
static int
svg_measure_data(
	struct dom_element *element,
	struct vec_path *path)
{
	struct wb_buffer text;
	const char *data;
	int complete;
	int present;
	int error;

	/* The data, then the commands it writes. */
	wb_buffer_init(&text);
	present = 0;
	error = svg_measure_text(element, "d", &text, &present);
	if (error == 0 && present) {
		data = wb_buffer_string(&text);
		complete = 0;
		error = svg_path_data_parse(data, path, &complete);
	}

	wb_buffer_release(&text);
	return error;
}

/* Appends the path through the points attribute's points, closed for a polygon; fewer than one point draws nothing. */
static int
svg_measure_points(
	struct dom_element *element,
	int closed,
	struct vec_path *path)
{
	struct wb_buffer text;
	const char *data;
	float *numbers;
	size_t count;
	size_t index;
	int present;
	int error;

	/* The attribute's text, and room for its numbers. */
	wb_buffer_init(&text);
	numbers = NULL;
	present = 0;
	count = 0;
	error = svg_measure_text(element, "points", &text, &present);
	if (error == 0 && present) {
		numbers = malloc(SVG_NUMBERS_MAX * sizeof(*numbers));
		if (numbers == NULL)
			error = ENOMEM;
	}

	/* The numbers read before an error of the list are drawn. */
	if (error == 0 && numbers != NULL) {
		data = wb_buffer_string(&text);
		error = svg_parse_numbers(data, numbers, SVG_NUMBERS_MAX, &count);
		if (error == EINVAL || error == ENOBUFS)
			error = 0;
	}

	/* A move to the first point, then lines to the others; the odd number at the end is dropped. */
	if (error == 0 && count >= 2) {
		error = vec_path_move_to(path, numbers[0], numbers[1]);
		for (index = 2; error == 0 && index + 1 < count; index += 2)
			error = vec_path_line_to(path, numbers[index], numbers[index + 1]);
		if (error == 0 && closed)
			error = vec_path_close(path);
	}

	free(numbers);
	wb_buffer_release(&text);
	return error;
}

/* Appends a line element's one straight line, from its attributes. */
static int
svg_measure_line(
	struct vm_realm *realm,
	struct dom_element *element,
	struct vec_path *path)
{
	static const char *const names[4] = { "x1", "y1", "x2", "y2" };
	double ends[4];
	int present;
	int index;
	int error;

	/* The four ends; a missing one is 0. */
	for (index = 0; index < 4; index++) {
		present = 0;
		error = bind_svg_length_pixels(realm, element, names[index], &ends[index], &present);
		if (error != 0)
			return error;
	}

	/* The line between them. */
	error = vec_path_move_to(path, (float)ends[0], (float)ends[1]);
	if (error != 0)
		return error;
	error = vec_path_line_to(path, (float)ends[2], (float)ends[3]);
	if (error != 0)
		return error;

	/* Succeeded: the line. */
	return 0;
}

/*
 * Appends the path of a rect, circle or ellipse, which its geometry
 * properties place: the computed ones of an element that is shown somewhere,
 * else its attributes.
 */
static int
svg_measure_box(
	struct vm_realm *realm,
	struct dom_element *element,
	struct vec_path *path)
{
	struct css_style *style;
	struct bind_window *window;
	int connected;
	int is_rect;
	int is_circle;
	int error;

	/* The computed style of an element in a document a window shows. */
	style = NULL;
	connected = dom_is_connected(&element->node);
	window = element->node.document->view;
	if (connected && window != NULL) {
		style = malloc(sizeof(*style));
		if (style == NULL)
			return ENOMEM;
		error = bind_svg_computed_style(window, element, style);
		if (error == ENOENT) {
			free(style);
			style = NULL;
		} else if (error != 0) {
			free(style);
			return error;
		}
	}

	/* The shape's own construction. */
	is_rect = vm_string_equal_ascii(element->local_name, "rect");
	is_circle = vm_string_equal_ascii(element->local_name, "circle");
	if (is_rect)
		error = svg_measure_rect(realm, element, style, path);
	else if (is_circle)
		error = svg_measure_circle(realm, element, style, path);
	else
		error = svg_measure_ellipse(realm, element, style, path);

	free(style);
	return error;
}

/* Appends a rect's path, with its corners rounded as rx and ry say; a rect of no size draws nothing. */
static int
svg_measure_rect(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct css_style *style,
	struct vec_path *path)
{
	struct vec_rrect rounded;
	double x;
	double y;
	double width;
	double height;
	double rx;
	double ry;
	int corner;
	int automatic;
	int rx_automatic;
	int ry_automatic;
	int error;

	/* Where the rect is, and its size. */
	error = svg_measure_length(realm, element, style, SVG_MEASURE_X, "x", &x, &automatic);
	if (error != 0)
		return error;
	error = svg_measure_length(realm, element, style, SVG_MEASURE_Y, "y", &y, &automatic);
	if (error != 0)
		return error;
	error = svg_measure_length(realm, element, style, SVG_MEASURE_WIDTH, "width", &width, &automatic);
	if (error != 0)
		return error;
	error = svg_measure_length(realm, element, style, SVG_MEASURE_HEIGHT, "height", &height, &automatic);
	if (error != 0)
		return error;
	if (!(width > 0) || !(height > 0))
		return 0;

	/* The corner radii: a negative one is auto. */
	error = svg_measure_length(realm, element, style, SVG_MEASURE_RX, "rx", &rx, &rx_automatic);
	if (error != 0)
		return error;
	error = svg_measure_length(realm, element, style, SVG_MEASURE_RY, "ry", &ry, &ry_automatic);
	if (error != 0)
		return error;
	if (rx < 0)
		rx_automatic = 1;
	if (ry < 0)
		ry_automatic = 1;

	/* An auto radius is the other one, or 0 when both are; no radius passes half the side. */
	if (rx_automatic && ry_automatic) {
		rx = 0;
		ry = 0;
	} else if (rx_automatic) {
		rx = ry;
	} else if (ry_automatic) {
		ry = rx;
	}
	if (rx > width / 2)
		rx = width / 2;
	if (ry > height / 2)
		ry = height / 2;

	/* Square corners when either radius is 0, else four rounded alike. */
	if (!(rx > 0) || !(ry > 0)) {
		error = vec_path_append_rect(path, (float)x, (float)y, (float)width, (float)height);
		return error;
	}
	rounded.rect.left = (float)x;
	rounded.rect.top = (float)y;
	rounded.rect.right = (float)(x + width);
	rounded.rect.bottom = (float)(y + height);
	for (corner = 0; corner < 4; corner++) {
		rounded.radii[corner][0] = (float)rx;
		rounded.radii[corner][1] = (float)ry;
	}
	error = vec_path_append_rounded_rect(path, &rounded);
	return error;
}

/* Appends a circle's path; a circle of no radius draws nothing. */
static int
svg_measure_circle(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct css_style *style,
	struct vec_path *path)
{
	double cx;
	double cy;
	double r;
	int automatic;
	int error;

	/* The centre and the radius. */
	error = svg_measure_length(realm, element, style, SVG_MEASURE_CX, "cx", &cx, &automatic);
	if (error != 0)
		return error;
	error = svg_measure_length(realm, element, style, SVG_MEASURE_CY, "cy", &cy, &automatic);
	if (error != 0)
		return error;
	error = svg_measure_length(realm, element, style, SVG_MEASURE_R, "r", &r, &automatic);
	if (error != 0)
		return error;
	if (!(r > 0))
		return 0;

	/* The whole circle. */
	error = vec_path_append_ellipse(path, (float)cx, (float)cy, (float)r, (float)r);
	return error;
}

/* Appends an ellipse's path; an ellipse of no radius draws nothing. */
static int
svg_measure_ellipse(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct css_style *style,
	struct vec_path *path)
{
	double cx;
	double cy;
	double rx;
	double ry;
	int automatic;
	int rx_automatic;
	int ry_automatic;
	int error;

	/* The centre and the radii. */
	error = svg_measure_length(realm, element, style, SVG_MEASURE_CX, "cx", &cx, &automatic);
	if (error != 0)
		return error;
	error = svg_measure_length(realm, element, style, SVG_MEASURE_CY, "cy", &cy, &automatic);
	if (error != 0)
		return error;
	error = svg_measure_length(realm, element, style, SVG_MEASURE_RX, "rx", &rx, &rx_automatic);
	if (error != 0)
		return error;
	error = svg_measure_length(realm, element, style, SVG_MEASURE_RY, "ry", &ry, &ry_automatic);
	if (error != 0)
		return error;

	/* An auto radius is the other one. */
	if (rx_automatic)
		rx = ry;
	if (ry_automatic)
		ry = rx;
	if (!(rx > 0) || !(ry > 0))
		return 0;

	/* The whole ellipse. */
	error = vec_path_append_ellipse(path, (float)cx, (float)cy, (float)rx, (float)ry);
	return error;
}

/*
 * Gives one of a shape's lengths in user units: from its computed style, or
 * from its attribute when it has none.  *automatic is set when the length is
 * auto: a keyword, or a missing attribute.
 */
static int
svg_measure_length(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct css_style *style,
	enum svg_measure_geometry which,
	const char *name,
	double *value,
	int *automatic)
{
	const struct css_length *length;
	double one;
	double basis;
	float zoom;
	float pixels;
	int present;
	int relative;
	int error;

	*value = 0;
	*automatic = 0;

	/* With no style the attribute is read; a missing one is auto. */
	if (style == NULL) {
		present = 0;
		error = bind_svg_length_pixels(realm, element, name, value, &present);
		if (error != 0)
			return error;
		if (!present)
			*automatic = 1;
		return 0;
	}

	/* The computed property: the width and height are CSS's own. */
	if (which == SVG_MEASURE_WIDTH)
		length = &style->width;
	else if (which == SVG_MEASURE_HEIGHT)
		length = &style->height;
	else
		length = &style->svg_geometry[which];

	/* Only pixels and what is of a whole are lengths; a keyword is auto. */
	relative = css_length_relative(length);
	if (length->unit != CSS_UNIT_PX && !relative) {
		*automatic = 1;
		return 0;
	}

	/* The engine's lengths are under the zoom; user units are not. */
	zoom = style->zoom_eff;
	if (!(zoom > 0.0f))
		zoom = 1.0f;

	/* A percentage is of the viewport the element is in. */
	basis = 0;
	if (relative) {
		one = 0;
		error = bind_svg_length_basis(realm, element, name, SVG_LENGTH_BASIS_VIEWPORT, &one);
		if (error != 0)
			return error;
		basis = one * 100.0;
	}
	pixels = css_length_at(length, (float)(basis * zoom));
	*value = pixels / zoom;

	/* Succeeded: the length. */
	return 0;
}

/* Gives the sum of the lengths of the lines, with the line that closes a closed contour. */
static double
svg_measure_total(
	const struct vec_lines *lines)
{
	const struct vec_contour *contour;
	const struct vec_vertex *from;
	const struct vec_vertex *to;
	double total;
	double step;
	size_t index;
	size_t edge;
	size_t edges;

	/* Every edge of every contour. */
	total = 0;
	for (index = 0; index < lines->contour_count; index++) {
		contour = &lines->contours[index];
		edges = contour->count - 1;
		if (contour->closed)
			edges = contour->count;
		for (edge = 0; edge < edges; edge++) {
			from = &lines->vertices[contour->first + edge];
			to = &lines->vertices[contour->first + (edge + 1) % contour->count];
			step = hypot((double)to->x - from->x, (double)to->y - from->y);
			total += step;
		}
	}

	/* The length of the whole path. */
	return total;
}

/*
 * Gives the point distance along the lines, which have a contour; past the
 * end it is the last point, the first one of a closed last contour.
 */
static void
svg_measure_at(
	const struct vec_lines *lines,
	double distance,
	struct vec_point *point)
{
	const struct vec_contour *contour;
	const struct vec_vertex *from;
	const struct vec_vertex *to;
	const struct vec_vertex *end;
	double remaining;
	double step;
	double part;
	size_t index;
	size_t edge;
	size_t edges;

	/* The edges in order, until the one the distance ends in. */
	remaining = distance;
	for (index = 0; index < lines->contour_count; index++) {
		contour = &lines->contours[index];
		edges = contour->count - 1;
		if (contour->closed)
			edges = contour->count;
		for (edge = 0; edge < edges; edge++) {
			from = &lines->vertices[contour->first + edge];
			to = &lines->vertices[contour->first + (edge + 1) % contour->count];
			step = hypot((double)to->x - from->x, (double)to->y - from->y);
			if (!(step > 0))
				continue;
			if (remaining <= step) {
				part = remaining / step;
				point->x = (float)(from->x + ((double)to->x - from->x) * part);
				point->y = (float)(from->y + ((double)to->y - from->y) * part);
				return;
			}
			remaining -= step;
		}
	}

	/* Past the end: where the path ends. */
	contour = &lines->contours[lines->contour_count - 1];
	end = &lines->vertices[contour->first + contour->count - 1];
	if (contour->closed)
		end = &lines->vertices[contour->first];
	point->x = end->x;
	point->y = end->y;
}
