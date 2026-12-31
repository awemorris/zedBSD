/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Motion path (CSS Motion Path Module Level 1): evaluates offset-path,
 * offset-distance, offset-position, offset-anchor, and offset-rotate into
 * a box's motion transform matrix, which composes between scale and
 * transform in the current transformation matrix.
 */

#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "dom/dom.h"
#include "layout/layout.h"
#include "net/net.h"
#include "svg/svg-pathdata.h"
#include "vector/vec-flatten.h"
#include "vm/vm.h"

/* Degrees to radians conversion constant. */
#define MOTION_PI	3.14159265358979323846

/* Tolerance in pixels for flattening motion paths into polylines. */
#define MOTION_TOLERANCE	0.002f

/* Forward declarations. */
static float motion_length(const struct css_length *length, float reference);
static int motion_same_vertex(const struct vec_vertex *a, const struct vec_vertex *b);
static float motion_joint_share(float before, float after);
static float motion_angle_wrap(float delta);
static int motion_eval_distance(const struct vec_path *path, const struct css_length *distance, float *x, float *y, float *angle);
static void motion_clamp_radii(float width, float height, float rx[4], float ry[4]);
static int motion_append_rrect(struct vec_path *path, float x, float y, float width, float height, const float rx[4], const float ry[4]);
static int motion_append_ellipse(struct vec_path *path, float cx, float cy, float rx, float ry);
static int motion_append_polygon(struct vec_path *path, const struct css_shape *spec, float ref_w, float ref_h);
static float motion_ray_length(int size_kind, float sx, float sy, float dx, float dy, float ref_w, float ref_h);
static void motion_reference_box(const struct layout_box *box, int box_kind, float out[4], float rx[4], float ry[4]);

/*
 * Evaluates a point and tangent angle (degrees, 0 = right, clockwise positive)
 * at a distance along a vector path.  percent selects percentage of total path
 * length; closed receives whether the last subpath is closed.
 * Returns 1 when a point was found, 0 for an empty path.
 */
int
layout_motion_point(
	const struct vec_path *path,
	float distance,
	int percent,
	int *closed,
	float *x,
	float *y,
	float *angle)
{
	struct vec_path_view view;
	struct vec_lines lines;
	const struct vec_contour *contour;
	const struct vec_vertex *verts;
	size_t c_index;
	size_t v_index;
	size_t seg_count;
	float total;
	float target;
	float acc;
	float dx;
	float dy;
	float seg_len;
	float t;
	float first_x;
	float first_y;
	float last_x;
	float last_y;
	float last_angle;
	int have_first;
	int have_segment;
	int is_closed;
	int error;

	if (closed != NULL)
		*closed = 0;
	if (path == NULL)
		return 0;

	/* Flattens the path into straight segments within MOTION_TOLERANCE. */
	vec_path_view_of(path, &view);
	vec_lines_init(&lines);
	error = vec_flatten(&view, NULL, MOTION_TOLERANCE, &lines);
	if (error != 0 || lines.contour_count == 0U || lines.vertex_count == 0U) {
		vec_lines_release(&lines);
		return 0;
	}

	/* Closedness follows the last subpath in the path. */
	is_closed = lines.contours[lines.contour_count - 1U].closed != 0;
	if (closed != NULL)
		*closed = is_closed;

	/* Sums total length across all contours and records the first vertex. */
	total = 0.0f;
	have_first = 0;
	first_x = 0.0f;
	first_y = 0.0f;
	for (c_index = 0U; c_index < lines.contour_count; c_index++) {
		contour = &lines.contours[c_index];
		if (contour->count == 0U)
			continue;
		verts = &lines.vertices[contour->first];
		if (!have_first) {
			first_x = verts[0].x;
			first_y = verts[0].y;
			have_first = 1;
		}
		seg_count = contour->closed ? contour->count : (contour->count > 0U ? contour->count - 1U : 0U);
		for (v_index = 0U; v_index < seg_count; v_index++) {
			size_t next = (v_index + 1U) % contour->count;

			dx = verts[next].x - verts[v_index].x;
			dy = verts[next].y - verts[v_index].y;
			total += sqrtf(dx * dx + dy * dy);
		}
	}
	if (!have_first) {
		vec_lines_release(&lines);
		return 0;
	}

	/* A zero-length path resolves to its starting vertex with angle 0. */
	if (total <= 1e-6f) {
		*x = first_x;
		*y = first_y;
		*angle = 0.0f;
		vec_lines_release(&lines);
		return 1;
	}

	/* Converts percentage and wraps (closed) or clamps (open) the distance. */
	target = percent ? (distance * total / 100.0f) : distance;
	if (is_closed) {
		target = fmodf(target, total);
		if (target < 0.0f)
			target += total;
	} else {
		if (target < 0.0f)
			target = 0.0f;
		if (target > total)
			target = total;
	}

	/* Walks segments to find the point and tangent (boundary picks the following segment). */
	acc = 0.0f;
	have_segment = 0;
	last_x = first_x;
	last_y = first_y;
	last_angle = 0.0f;
	for (c_index = 0U; c_index < lines.contour_count; c_index++) {
		contour = &lines.contours[c_index];
		if (contour->count < 2U)
			continue;
		verts = &lines.vertices[contour->first];
		seg_count = contour->closed ? contour->count : contour->count - 1U;
		for (v_index = 0U; v_index < seg_count; v_index++) {
			size_t next = (v_index + 1U) % contour->count;

			dx = verts[next].x - verts[v_index].x;
			dy = verts[next].y - verts[v_index].y;
			seg_len = sqrtf(dx * dx + dy * dy);
			if (seg_len <= 1e-6f)
				continue;
			last_angle = (float)(atan2((double)dy, (double)dx) * 180.0 / MOTION_PI);
			last_x = verts[next].x;
			last_y = verts[next].y;
			have_segment = 1;
			if (target < acc + seg_len) {
				float a0;
				float a1;
				float d_prev;
				float d_next;

				t = (target - acc) / seg_len;
				*x = verts[v_index].x + t * dx;
				*y = verts[v_index].y + t * dy;

				/* Smoothly interpolates tangent across C1-continuous flattened curve vertices. */
				a0 = last_angle;
				a1 = last_angle;
				if (v_index > 0U || contour->closed) {
					size_t prev = v_index > 0U ? v_index - 1U : contour->count - 1U;
					float pdx;
					float pdy;

					/* A curve that ends where it starts has that vertex twice. */
					if (contour->closed && motion_same_vertex(&verts[prev], &verts[v_index]))
						prev = (prev + contour->count - 1U) % contour->count;
					pdx = verts[v_index].x - verts[prev].x;
					pdy = verts[v_index].y - verts[prev].y;

					if (pdx * pdx + pdy * pdy > 1e-12f) {
						float pa = (float)(atan2((double)pdy, (double)pdx) * 180.0 / MOTION_PI);

						d_prev = motion_angle_wrap(last_angle - pa);
						if (fabsf(d_prev) < 10.0f)
							a0 = pa + d_prev * motion_joint_share(sqrtf(pdx * pdx + pdy * pdy), seg_len);
					}
				}
				if (v_index + 1U < seg_count || contour->closed) {
					size_t next2 = (next + 1U) % contour->count;
					float ndx;
					float ndy;

					if (contour->closed && motion_same_vertex(&verts[next2], &verts[next]))
						next2 = (next2 + 1U) % contour->count;
					ndx = verts[next2].x - verts[next].x;
					ndy = verts[next2].y - verts[next].y;

					if (ndx * ndx + ndy * ndy > 1e-12f) {
						float na = (float)(atan2((double)ndy, (double)ndx) * 180.0 / MOTION_PI);

						d_next = motion_angle_wrap(na - last_angle);
						if (fabsf(d_next) < 10.0f)
							a1 = last_angle + d_next * motion_joint_share(seg_len, sqrtf(ndx * ndx + ndy * ndy));
					}
				}
				*angle = a0 + t * motion_angle_wrap(a1 - a0);
				vec_lines_release(&lines);
				return 1;
			}
			acc += seg_len;
		}
	}

	/* At or past the end of the path: uses the final segment's endpoint and tangent. */
	*x = have_segment ? last_x : first_x;
	*y = have_segment ? last_y : first_y;
	*angle = have_segment ? last_angle : 0.0f;
	vec_lines_release(&lines);
	return 1;
}

/*
 * The node whose element a box's url() belongs to: the box's own, or for a
 * ::before or ::after box its element's.  NULL when it cannot be told.
 */
static const struct dom_node *
motion_url_owner(
	const struct layout_box *box)
{
	if (box->node != NULL)
		return box->node;

	/* Only these two pseudo-elements' boxes stand in their element's box. */
	if (box->pseudo != CSS_PSEUDO_ELEMENT_BEFORE && box->pseudo != CSS_PSEUDO_ELEMENT_AFTER)
		return NULL;
	if (box->parent == NULL)
		return NULL;
	return box->parent->node;
}

/*
 * Finds the first element of an id in the tree the owner stands in: its
 * document, or its shadow tree (NULL in *target when there is none).
 * Returns zero, or nonzero when the tree cannot be searched.
 */
static int
motion_url_find(
	const struct dom_node *owner,
	const char *name,
	struct dom_element **target)
{
	const struct dom_node *root;
	const struct dom_node *walk;
	const struct vm_string *id;

	*target = NULL;
	root = dom_tree_root(owner);
	if (root->type == DOM_DOCUMENT)
		return dom_document_first_id(owner->document, name, target);
	if (dom_shadow_of(root) == NULL)
		return EINVAL;

	for (walk = root->first_child; walk != NULL; ) {
		if (walk->type == DOM_ELEMENT) {
			id = dom_attribute_ascii((const struct dom_element *)walk, "id");
			if (id != NULL && vm_string_equal_ascii(id, name)) {
				*target = (struct dom_element *)walk;
				return 0;
			}
		}

		/* The next node in tree order within the shadow root. */
		if (walk->first_child != NULL) {
			walk = walk->first_child;
			continue;
		}
		while (walk != root && walk->next == NULL)
			walk = walk->parent;
		walk = walk == root ? NULL : walk->next;
	}
	return 0;
}

/*
 * Tells whether an id names no shape in the owner's tree: no element, or an
 * element that is not an SVG shape.  A name that is not plain ASCII, or a
 * tree that cannot be searched, is not told (0).
 */
static int
motion_url_names_no_shape(
	const struct dom_node *owner,
	const char *name,
	size_t length)
{
	static const char *const shapes[] = { "circle", "ellipse", "line", "path", "polygon", "polyline", "rect" };
	struct dom_element *target;
	size_t index;

	for (index = 0U; index < length; index++) {
		if (name[index] == '\0' || (unsigned char)name[index] >= 0x80U)
			return 0;
	}
	if (motion_url_find(owner, name, &target) != 0)
		return 0;

	if (target == NULL || target->ns != DOM_NS_SVG || target->local_name == NULL)
		return 1;
	for (index = 0U; index < sizeof(shapes) / sizeof(shapes[0]); index++) {
		if (vm_string_equal_ascii(target->local_name, shapes[index]))
			return 0;
	}
	return 1;
}

/*
 * Tells whether a same-document url() names no shape, so that offset-path
 * places the box as path("m 0 0") does.  The fragment is looked up as it is
 * written and with its percent escapes decoded.  A shape is not followed
 * yet, and a box whose reference cannot be judged is not moved either.
 */
static int
motion_url_unresolved(
	const struct layout_box *box,
	const struct vm_string *url)
{
	struct wb_buffer written;
	struct wb_buffer decoded;
	const struct dom_node *owner;
	const char *name;
	size_t length;
	int unresolved;
	int error;

	/* Only a fragment names an element of this document. */
	if (url == NULL || url->length < 2U || vm_string_at(url, 0) != '#')
		return 0;

	/* The element whose tree the name is looked up in. */
	owner = motion_url_owner(box);
	if (owner == NULL || owner->document == NULL)
		return 0;

	/* The name after the '#', in UTF-8, as written and decoded. */
	wb_buffer_init(&written);
	wb_buffer_init(&decoded);
	unresolved = 0;
	error = vm_string_to_utf8(url, &written);
	if (error == 0) {
		name = wb_buffer_string(&written) + 1;
		length = written.length - 1U;
		error = net_percent_decode(name, length, &decoded);
		if (error == 0 && motion_url_names_no_shape(owner, name, length))
			unresolved = motion_url_names_no_shape(owner, wb_buffer_string(&decoded), decoded.length);
	}
	wb_buffer_release(&written);
	wb_buffer_release(&decoded);
	return unresolved;
}

/*
 * Computes the motion path transform matrix for box at pre-transform border-box
 * document position (x, y) and stores it in box->motion->matrix.
 */
void
layout_motion_place(
	struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	const struct css_style *style;
	const struct css_offset_path *op;
	const struct css_shape *spec;
	struct vec_path path;
	struct vec_matrix zoom_mat;
	float ref_box[4];
	float cb_rx[4];
	float cb_ry[4];
	float rx[4];
	float ry[4];
	float box_x;
	float box_y;
	float box_w;
	float box_h;
	float b_rel_x;
	float b_rel_y;
	float px;
	float py;
	float angle;
	float doc_px;
	float doc_py;
	float sx;
	float sy;
	float dx;
	float dy;
	float ray_len;
	float used_dist;
	float cx;
	float cy;
	float rad_x;
	float rad_y;
	float ix;
	float iy;
	float iw;
	float ih;
	float origin_x;
	float origin_y;
	float anchor_x;
	float anchor_y;
	float rot_deg;
	float zoom;
	double rad;
	double cosine;
	double sine;
	float off_x;
	float off_y;
	int complete;
	int have_point;
	int box_kind;
	int index;

	if (box == NULL || box->motion == NULL || box->style == NULL)
		return;
	style = box->style;
	op = style->offset_path;
	if (op == NULL || op->kind == 0) {
		box->motion->set = 0;
		css_matrix_identity(&box->motion->matrix);
		return;
	}
	if (op->kind == CSS_OFFSET_URL) {
		if (!motion_url_unresolved(box, op->url)) {
			box->motion->set = 0;
			css_matrix_identity(&box->motion->matrix);
			return;
		}
	}

	/* Border box position and size in CSS pixels. */
	box_x = layout_to_px(x);
	box_y = layout_to_px(y);
	box_w = layout_to_px(box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT]);
	box_h = layout_to_px(box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM]);

	/* Reference box from containing block (or viewport). */
	box_kind = op->box != 0 ? op->box : (op->shape != NULL && op->shape->box != 0 ? op->shape->box : CSS_SHAPE_BORDER_BOX);
	motion_reference_box(box, box_kind, ref_box, cb_rx, cb_ry);
	b_rel_x = box_x - ref_box[0];
	b_rel_y = box_y - ref_box[1];

	/* Evaluates the point (doc_px, doc_py) and path tangent angle (degrees). */
	have_point = 0;
	doc_px = box_x;
	doc_py = box_y;
	angle = 0.0f;
	if (op->kind == CSS_OFFSET_URL) {
		/* Unresolved same-document url(#id) acts like path("m 0 0"): anchored at box top-left, angle 0. */
		doc_px = box_x;
		doc_py = box_y;
		angle = 0.0f;
		have_point = 1;
	} else if (op->kind == CSS_OFFSET_RAY) {
		/* Starting position of ray(): at <position>, offset-position, auto (box top-left), or normal (center). */
		if (op->at_given) {
			sx = motion_length(&op->at[0], ref_box[2]);
			sy = motion_length(&op->at[1], ref_box[3]);
		} else if (style->offset_position_kind == 2) {
			sx = motion_length(&style->offset_position[0], ref_box[2]);
			sy = motion_length(&style->offset_position[1], ref_box[3]);
		} else if (style->offset_position_kind == 1) {
			sx = b_rel_x;
			sy = b_rel_y;
		} else {
			sx = ref_box[2] * 0.5f;
			sy = ref_box[3] * 0.5f;
		}

		/* Direction vector (0deg is up, clockwise positive). */
		rad = (double)op->angle * MOTION_PI / 180.0;
		dx = (float)sin(rad);
		dy = (float)(-cos(rad));
		ray_len = motion_ray_length(op->size, sx, sy, dx, dy, ref_box[2], ref_box[3]);
		if (op->contain) {
			float half_max = fmaxf(box_w, box_h) * 0.5f;

			ray_len = fmaxf(ray_len - half_max, 0.0f);
		}
		used_dist = motion_length(&style->offset_distance, ray_len);
		doc_px = ref_box[0] + sx + used_dist * dx;
		doc_py = ref_box[1] + sy + used_dist * dy;
		angle = op->angle - 90.0f;
		have_point = 1;
	} else {
		vec_path_init(&path);
		if (op->kind == CSS_OFFSET_PATH_DATA && op->data != NULL) {
			/* path() is anchored at the box's own border-box top-left and scaled by zoom_eff. */
			complete = 0;
			if (svg_path_data_parse(op->data, &path, &complete) == 0) {
				zoom = style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f;
				if (fabsf(zoom - 1.0f) > 1e-5f) {
					zoom_mat.a = zoom;
					zoom_mat.b = 0.0f;
					zoom_mat.c = 0.0f;
					zoom_mat.d = zoom;
					zoom_mat.e = 0.0f;
					zoom_mat.f = 0.0f;
					vec_path_transform(&path, &zoom_mat);
				}
				if (motion_eval_distance(&path, &style->offset_distance, &px, &py, &angle)) {
					doc_px = box_x + px;
					doc_py = box_y + py;
					have_point = 1;
				}
			}
		} else if (op->kind == CSS_OFFSET_BOX) {
			/* Coord-box alone uses the containing block's border-radius corners. */
			if (motion_append_rrect(&path, 0.0f, 0.0f, ref_box[2], ref_box[3], cb_rx, cb_ry) == 0) {
				if (motion_eval_distance(&path, &style->offset_distance, &px, &py, &angle)) {
					doc_px = ref_box[0] + px;
					doc_py = ref_box[1] + py;
					have_point = 1;
				}
			}
		} else if (op->kind == CSS_OFFSET_SHAPE && op->shape != NULL) {
			spec = op->shape;
			if (spec->kind == CSS_SHAPE_CIRCLE || spec->kind == CSS_SHAPE_ELLIPSE) {
				/* Center: explicit at, offset-position, auto (box top-left), or normal (50% 50%). */
				if (spec->at_given) {
					cx = motion_length(&spec->at[0], ref_box[2]);
					cy = motion_length(&spec->at[1], ref_box[3]);
					if (spec->at_end[0])
						cx = ref_box[2] - cx;
					if (spec->at_end[1])
						cy = ref_box[3] - cy;
				} else if (style->offset_position_kind == 2) {
					cx = motion_length(&style->offset_position[0], ref_box[2]);
					cy = motion_length(&style->offset_position[1], ref_box[3]);
				} else if (style->offset_position_kind == 1) {
					cx = b_rel_x;
					cy = b_rel_y;
				} else {
					cx = ref_box[2] * 0.5f;
					cy = ref_box[3] * 0.5f;
				}
				if (spec->kind == CSS_SHAPE_CIRCLE) {
					if (spec->radius_keyword[0] == CSS_SHAPE_CLOSEST)
						rad_x = fminf(fminf(fabsf(cx), fabsf(ref_box[2] - cx)), fminf(fabsf(cy), fabsf(ref_box[3] - cy)));
					else if (spec->radius_keyword[0] == CSS_SHAPE_FARTHEST)
						rad_x = fmaxf(fmaxf(fabsf(cx), fabsf(ref_box[2] - cx)), fmaxf(fabsf(cy), fabsf(ref_box[3] - cy)));
					else
						rad_x = motion_length(&spec->radius[0], sqrtf((ref_box[2] * ref_box[2] + ref_box[3] * ref_box[3]) / 2.0f));
					rad_y = rad_x;
				} else {
					if (spec->radius_keyword[0] == CSS_SHAPE_CLOSEST)
						rad_x = fminf(fabsf(cx), fabsf(ref_box[2] - cx));
					else if (spec->radius_keyword[0] == CSS_SHAPE_FARTHEST)
						rad_x = fmaxf(fabsf(cx), fabsf(ref_box[2] - cx));
					else
						rad_x = motion_length(&spec->radius[0], ref_box[2]);
					if (spec->radius_keyword[1] == CSS_SHAPE_CLOSEST)
						rad_y = fminf(fabsf(cy), fabsf(ref_box[3] - cy));
					else if (spec->radius_keyword[1] == CSS_SHAPE_FARTHEST)
						rad_y = fmaxf(fabsf(cy), fabsf(ref_box[3] - cy));
					else
						rad_y = motion_length(&spec->radius[1], ref_box[3]);
				}
				rad_x = fmaxf(rad_x, 0.0f);
				rad_y = fmaxf(rad_y, 0.0f);
				motion_append_ellipse(&path, cx, cy, rad_x, rad_y);
			} else if (spec->kind == CSS_SHAPE_INSET) {
				ix = motion_length(&spec->inset[CSS_LEFT], ref_box[2]);
				iy = motion_length(&spec->inset[CSS_TOP], ref_box[3]);
				iw = fmaxf(ref_box[2] - motion_length(&spec->inset[CSS_RIGHT], ref_box[2]) - ix, 0.0f);
				ih = fmaxf(ref_box[3] - motion_length(&spec->inset[CSS_BOTTOM], ref_box[3]) - iy, 0.0f);
				memset(rx, 0, sizeof(rx));
				memset(ry, 0, sizeof(ry));
				if (spec->rounded) {
					for (index = 0; index < 4; index++) {
						rx[index] = fmaxf(motion_length(&spec->round[index][0], ref_box[2]), 0.0f);
						ry[index] = fmaxf(motion_length(&spec->round[index][1], ref_box[3]), 0.0f);
					}
					motion_clamp_radii(iw, ih, rx, ry);
				}
				motion_append_rrect(&path, ix, iy, iw, ih, rx, ry);
			} else if (spec->kind == CSS_SHAPE_POLYGON) {
				motion_append_polygon(&path, spec, ref_box[2], ref_box[3]);
			} else if (spec->kind == CSS_SHAPE_PATH && spec->path_data != NULL) {
				complete = 0;
				svg_path_data_parse(spec->path_data, &path, &complete);
			}
			if (motion_eval_distance(&path, &style->offset_distance, &px, &py, &angle)) {
				doc_px = ref_box[0] + px;
				doc_py = ref_box[1] + py;
				have_point = 1;
			}
		}
		vec_path_release(&path);
	}

	if (!have_point) {
		box->motion->set = 0;
		css_matrix_identity(&box->motion->matrix);
		return;
	}

	/* Rotation: fixed angle alone, or tangent + offset_rotate (reverse already adds 180deg). */
	rot_deg = style->offset_rotate_fixed ? style->offset_rotate : (angle + style->offset_rotate);

	/* transform-origin O and offset-anchor A relative to border box top-left. */
	origin_x = motion_length(&style->transform_origin[0], box_w);
	origin_y = motion_length(&style->transform_origin[1], box_h);
	if (style->offset_anchor_set) {
		anchor_x = motion_length(&style->offset_anchor[0], box_w);
		anchor_y = motion_length(&style->offset_anchor[1], box_h);
	} else {
		anchor_x = origin_x;
		anchor_y = origin_y;
	}

	/* M_offset = translate(P - B - O) * rotate(rot_deg) * translate(O - A). */
	rad = (double)rot_deg * MOTION_PI / 180.0;
	cosine = cos(rad);
	sine = sin(rad);
	if (fabs(cosine) < 1e-7)
		cosine = 0.0;
	if (fabs(sine) < 1e-7)
		sine = 0.0;
	off_x = origin_x - anchor_x;
	off_y = origin_y - anchor_y;
	box->motion->matrix.a = (float)cosine;
	box->motion->matrix.b = (float)sine;
	box->motion->matrix.c = (float)(-sine);
	box->motion->matrix.d = (float)cosine;
	box->motion->matrix.e = (doc_px - box_x - origin_x) + (float)(cosine * (double)off_x - sine * (double)off_y);
	box->motion->matrix.f = (doc_py - box_y - origin_y) + (float)(sine * (double)off_x + cosine * (double)off_y);
	box->motion->set = 1;
}

/* Tells whether two vertices of a flattened path are at one place. */
static int
motion_same_vertex(
	const struct vec_vertex *a,
	const struct vec_vertex *b)
{
	return fabsf(a->x - b->x) <= 1e-4f && fabsf(a->y - b->y) <= 1e-4f;
}

/*
 * Tells how far the tangent at the joint of two segments has turned from the first's to the second's (0 to 1): halfway
 * between two chords of a curve; a segment much longer than the other is a line, which the curve starts or ends along.
 */
static float
motion_joint_share(
	float before,
	float after)
{
	if (before > 3.0f * after)
		return 0.0f;
	if (after > 3.0f * before)
		return 1.0f;
	return 0.5f;
}

/* Wraps an angle difference in degrees into (-180, 180]. */
static float
motion_angle_wrap(
	float delta)
{
	while (delta > 180.0f)
		delta -= 360.0f;
	while (delta <= -180.0f)
		delta += 360.0f;
	return delta;
}

/* Evaluates a CSS length/percentage/calc offset-distance along a vector path. */
static int
motion_eval_distance(
	const struct vec_path *path,
	const struct css_length *distance,
	float *x,
	float *y,
	float *angle)
{
	struct vec_path_view view;
	struct vec_lines lines;
	const struct vec_contour *c;
	const struct vec_vertex *vs;
	size_t ci;
	size_t vi;
	size_t sc;
	float total;
	float used;
	int percent;
	int closed;

	percent = css_length_relative(distance);
	if (!percent)
		return layout_motion_point(path, distance->value + distance->offset, 0, &closed, x, y, angle);
	if (distance->unit == CSS_UNIT_PERCENT && distance->offset == 0.0f)
		return layout_motion_point(path, distance->value, 1, &closed, x, y, angle);

	/* Mixed calc(% + px), or a kept calculation: measures total flattened path length first. */
	vec_path_view_of(path, &view);
	vec_lines_init(&lines);
	total = 0.0f;
	if (vec_flatten(&view, NULL, MOTION_TOLERANCE, &lines) == 0) {
		for (ci = 0U; ci < lines.contour_count; ci++) {
			c = &lines.contours[ci];
			if (c->count < 2U)
				continue;
			vs = &lines.vertices[c->first];
			sc = c->closed ? c->count : c->count - 1U;
			for (vi = 0U; vi < sc; vi++) {
				size_t nxt = (vi + 1U) % c->count;
				float ddx = vs[nxt].x - vs[vi].x;
				float ddy = vs[nxt].y - vs[vi].y;

				total += sqrtf(ddx * ddx + ddy * ddy);
			}
		}
	}
	vec_lines_release(&lines);
	used = motion_length(distance, total);
	return layout_motion_point(path, used, 0, &closed, x, y, angle);
}

/* Resolves a CSS length or percentage against a reference size in CSS pixels. */
static float
motion_length(
	const struct css_length *length,
	float reference)
{
	if (css_length_relative(length))
		return css_length_at(length, reference);
	return length->value + length->offset;
}

/* Shrinks corner radii proportionally when adjacent radii exceed a side length. */
static void
motion_clamp_radii(
	float width,
	float height,
	float rx[4],
	float ry[4])
{
	float scale;
	float sum;
	int index;

	for (index = 0; index < 4; index++) {
		if (rx[index] <= 0.0f || ry[index] <= 0.0f) {
			rx[index] = 0.0f;
			ry[index] = 0.0f;
		}
	}
	scale = 1.0f;
	sum = rx[0] + rx[1];
	if (sum > width && sum > 0.0f)
		scale = fminf(scale, width / sum);
	sum = rx[3] + rx[2];
	if (sum > width && sum > 0.0f)
		scale = fminf(scale, width / sum);
	sum = ry[0] + ry[3];
	if (sum > height && sum > 0.0f)
		scale = fminf(scale, height / sum);
	sum = ry[1] + ry[2];
	if (sum > height && sum > 0.0f)
		scale = fminf(scale, height / sum);
	for (index = 0; index < 4; index++) {
		rx[index] *= scale;
		ry[index] *= scale;
	}
}

/* Appends a clockwise rounded rectangle starting at the top edge after the top-left corner. */
static int
motion_append_rrect(
	struct vec_path *path,
	float x,
	float y,
	float width,
	float height,
	const float rx[4],
	const float ry[4])
{
	int error;

	error = vec_path_move_to(path, x + rx[0], y);
	if (error == 0)
		error = vec_path_line_to(path, x + width - rx[1], y);
	if (error == 0 && rx[1] > 0.0f && ry[1] > 0.0f)
		error = vec_path_arc_to(path, rx[1], ry[1], 0.0f, 0, 1, x + width, y + ry[1]);
	if (error == 0)
		error = vec_path_line_to(path, x + width, y + height - ry[2]);
	if (error == 0 && rx[2] > 0.0f && ry[2] > 0.0f)
		error = vec_path_arc_to(path, rx[2], ry[2], 0.0f, 0, 1, x + width - rx[2], y + height);
	if (error == 0)
		error = vec_path_line_to(path, x + rx[3], y + height);
	if (error == 0 && rx[3] > 0.0f && ry[3] > 0.0f)
		error = vec_path_arc_to(path, rx[3], ry[3], 0.0f, 0, 1, x, y + height - ry[3]);
	if (error == 0)
		error = vec_path_line_to(path, x, y + ry[0]);
	if (error == 0 && rx[0] > 0.0f && ry[0] > 0.0f)
		error = vec_path_arc_to(path, rx[0], ry[0], 0.0f, 0, 1, x + rx[0], y);
	if (error == 0)
		error = vec_path_close(path);
	return error;
}

/* Appends a clockwise ellipse starting at 3 o'clock (cx + rx, cy) using eight 45-degree arcs. */
static int
motion_append_ellipse(
	struct vec_path *path,
	float cx,
	float cy,
	float rx,
	float ry)
{
	static const double step = MOTION_PI / 4.0;
	int index;
	int error;

	if (rx <= 0.0f || ry <= 0.0f)
		return vec_path_move_to(path, cx, cy);
	error = vec_path_move_to(path, cx + rx, cy);
	for (index = 1; index <= 8 && error == 0; index++) {
		double a = step * (double)index;
		float ex = index == 8 ? cx + rx : (float)((double)cx + (double)rx * cos(a));
		float ey = index == 8 ? cy : (float)((double)cy + (double)ry * sin(a));

		error = vec_path_arc_to(path, rx, ry, 0.0f, 0, 1, ex, ey);
	}
	if (error == 0)
		error = vec_path_close(path);
	return error;
}

/*
 * Appends a closed polygon path, rounding vertices when round <length> is positive: with circles of that radius that
 * touch both edges, no farther than halfway along them; the path then starts halfway along the closing edge.
 */
static int
motion_append_polygon(
	struct vec_path *path,
	const struct css_shape *spec,
	float ref_w,
	float ref_h)
{
	float *xs;
	float *ys;
	float round_r;
	unsigned count;
	unsigned index;
	int error;

	count = spec->point_count;
	if (count == 0U)
		return 0;
	xs = malloc(count * sizeof(*xs));
	ys = malloc(count * sizeof(*ys));
	if (xs == NULL || ys == NULL) {
		free(xs);
		free(ys);
		return ENOMEM;
	}
	for (index = 0U; index < count; index++) {
		xs[index] = motion_length(&spec->points[index][0], ref_w);
		ys[index] = motion_length(&spec->points[index][1], ref_h);
	}
	round_r = spec->rounded ? fmaxf(motion_length(&spec->round[0][0], ref_w), 0.0f) : 0.0f;
	error = 0;
	if (round_r <= 0.0f || count < 3U) {
		error = vec_path_move_to(path, xs[0], ys[0]);
		for (index = 1U; index < count && error == 0; index++)
			error = vec_path_line_to(path, xs[index], ys[index]);
		if (error == 0)
			error = vec_path_close(path);
	} else {
		for (index = 0U; index < count && error == 0; index++) {
			unsigned prev = (index + count - 1U) % count;
			unsigned next = (index + 1U) % count;
			float v1x = xs[prev] - xs[index];
			float v1y = ys[prev] - ys[index];
			float v2x = xs[next] - xs[index];
			float v2y = ys[next] - ys[index];
			float len1 = sqrtf(v1x * v1x + v1y * v1y);
			float len2 = sqrtf(v2x * v2x + v2y * v2y);
			float cross = v2x * v1y - v2y * v1x;
			float slope = fabsf(cross) / fmaxf(len1 * len2 + v1x * v2x + v1y * v2y, 1e-6f);
			float cut = fminf(round_r / fmaxf(slope, 1e-6f), fminf(len1 * 0.5f, len2 * 0.5f));
			float p1x = len1 > 1e-6f ? xs[index] + v1x * (cut / len1) : xs[index];
			float p1y = len1 > 1e-6f ? ys[index] + v1y * (cut / len1) : ys[index];
			float p2x = len2 > 1e-6f ? xs[index] + v2x * (cut / len2) : xs[index];
			float p2y = len2 > 1e-6f ? ys[index] + v2y * (cut / len2) : ys[index];

			if (index == 0U)
				error = vec_path_move_to(path, xs[index] + v1x * 0.5f, ys[index] + v1y * 0.5f);
			if (error == 0)
				error = vec_path_line_to(path, p1x, p1y);
			if (error == 0 && cut * slope > 1e-6f)
				error = vec_path_arc_to(path, cut * slope, cut * slope, 0.0f, 0, cross > 0.0f, p2x, p2y);
			else if (error == 0)
				error = vec_path_line_to(path, p2x, p2y);
		}
		if (error == 0)
			error = vec_path_close(path);
	}
	free(xs);
	free(ys);
	return error;
}

/* Computes the ray() length for closest-side, closest-corner, farthest-side, farthest-corner, or sides. */
static float
motion_ray_length(
	int size_kind,
	float sx,
	float sy,
	float dx,
	float dy,
	float ref_w,
	float ref_h)
{
	float d_left;
	float d_right;
	float d_top;
	float d_bottom;
	float corners[4];
	float best;
	float t;
	int found;

	d_left = fabsf(sx);
	d_right = fabsf(ref_w - sx);
	d_top = fabsf(sy);
	d_bottom = fabsf(ref_h - sy);
	switch (size_kind) {
	case CSS_RAY_CLOSEST_SIDE:
		return fminf(fminf(d_left, d_right), fminf(d_top, d_bottom));
	case CSS_RAY_FARTHEST_SIDE:
		return fmaxf(fmaxf(d_left, d_right), fmaxf(d_top, d_bottom));
	case CSS_RAY_CLOSEST_CORNER:
		corners[0] = hypotf(sx, sy);
		corners[1] = hypotf(ref_w - sx, sy);
		corners[2] = hypotf(sx, ref_h - sy);
		corners[3] = hypotf(ref_w - sx, ref_h - sy);
		return fminf(fminf(corners[0], corners[1]), fminf(corners[2], corners[3]));
	case CSS_RAY_FARTHEST_CORNER:
		corners[0] = hypotf(sx, sy);
		corners[1] = hypotf(ref_w - sx, sy);
		corners[2] = hypotf(sx, ref_h - sy);
		corners[3] = hypotf(ref_w - sx, ref_h - sy);
		return fmaxf(fmaxf(corners[0], corners[1]), fmaxf(corners[2], corners[3]));
	case CSS_RAY_SIDES:
		if (sx < 0.0f || sx > ref_w || sy < 0.0f || sy > ref_h)
			return 0.0f;
		best = 0.0f;
		found = 0;
		if (fabsf(dx) > 1e-6f) {
			t = (dx > 0.0f ? (ref_w - sx) : (0.0f - sx)) / dx;
			if (t >= 0.0f && (!found || t < best)) {
				best = t;
				found = 1;
			}
		}
		if (fabsf(dy) > 1e-6f) {
			t = (dy > 0.0f ? (ref_h - sy) : (0.0f - sy)) / dy;
			if (t >= 0.0f && (!found || t < best)) {
				best = t;
				found = 1;
			}
		}
		return found ? best : 0.0f;
	default:
		return 0.0f;
	}
}

/* Resolves the containing block's coord-box rectangle (document px) and adjusted border-radius corners. */
static void
motion_reference_box(
	const struct layout_box *box,
	int box_kind,
	float out[4],
	float rx[4],
	float ry[4])
{
	const struct layout_box *cb;
	layout_unit radii[4][2];
	float left;
	float top;
	float right;
	float bottom;
	float dx_l;
	float dx_r;
	float dy_t;
	float dy_b;
	int index;

	memset(rx, 0, 4U * sizeof(rx[0]));
	memset(ry, 0, 4U * sizeof(ry[0]));
	if (box->out_of_flow) {
		cb = layout_containing_box(box);
	} else {
		cb = box->parent;
		while (cb != NULL && cb->kind == LAYOUT_INLINE)
			cb = cb->parent;
	}
	if (cb == NULL) {
		out[0] = 0.0f;
		out[1] = 0.0f;
		out[2] = box->motion->view_width;
		out[3] = box->motion->view_height;
		return;
	}

	left = layout_to_px(cb->x);
	top = layout_to_px(cb->y);
	right = left + layout_to_px(cb->border[CSS_LEFT] + cb->padding[CSS_LEFT] + cb->width + cb->padding[CSS_RIGHT] + cb->border[CSS_RIGHT]);
	bottom = top + layout_to_px(cb->border[CSS_TOP] + cb->padding[CSS_TOP] + cb->height + cb->padding[CSS_BOTTOM] + cb->border[CSS_BOTTOM]);

	if (layout_border_radii(cb, radii)) {
		for (index = 0; index < 4; index++) {
			rx[index] = layout_to_px(radii[index][0]);
			ry[index] = layout_to_px(radii[index][1]);
		}
	}

	dx_l = 0.0f;
	dx_r = 0.0f;
	dy_t = 0.0f;
	dy_b = 0.0f;
	if (box_kind == CSS_SHAPE_MARGIN_BOX) {
		dx_l = -layout_to_px(cb->margin[CSS_LEFT]);
		dx_r = -layout_to_px(cb->margin[CSS_RIGHT]);
		dy_t = -layout_to_px(cb->margin[CSS_TOP]);
		dy_b = -layout_to_px(cb->margin[CSS_BOTTOM]);
	} else if (box_kind == CSS_SHAPE_PADDING_BOX) {
		dx_l = layout_to_px(cb->border[CSS_LEFT]);
		dx_r = layout_to_px(cb->border[CSS_RIGHT]);
		dy_t = layout_to_px(cb->border[CSS_TOP]);
		dy_b = layout_to_px(cb->border[CSS_BOTTOM]);
	} else if (box_kind == CSS_SHAPE_CONTENT_BOX || box_kind == CSS_SHAPE_FILL_BOX) {
		dx_l = layout_to_px(cb->border[CSS_LEFT] + cb->padding[CSS_LEFT]);
		dx_r = layout_to_px(cb->border[CSS_RIGHT] + cb->padding[CSS_RIGHT]);
		dy_t = layout_to_px(cb->border[CSS_TOP] + cb->padding[CSS_TOP]);
		dy_b = layout_to_px(cb->border[CSS_BOTTOM] + cb->padding[CSS_BOTTOM]);
	}
	left += dx_l;
	top += dy_t;
	right -= dx_r;
	bottom -= dy_b;
	out[0] = left;
	out[1] = top;
	out[2] = fmaxf(right - left, 0.0f);
	out[3] = fmaxf(bottom - top, 0.0f);

	/* Adjusts border-radius corners for the selected coord-box. */
	if (dx_l != 0.0f || dx_r != 0.0f || dy_t != 0.0f || dy_b != 0.0f) {
		rx[0] = rx[0] > 0.0f ? fmaxf(rx[0] - dx_l, 0.0f) : 0.0f;
		ry[0] = ry[0] > 0.0f ? fmaxf(ry[0] - dy_t, 0.0f) : 0.0f;
		rx[1] = rx[1] > 0.0f ? fmaxf(rx[1] - dx_r, 0.0f) : 0.0f;
		ry[1] = ry[1] > 0.0f ? fmaxf(ry[1] - dy_t, 0.0f) : 0.0f;
		rx[2] = rx[2] > 0.0f ? fmaxf(rx[2] - dx_r, 0.0f) : 0.0f;
		ry[2] = ry[2] > 0.0f ? fmaxf(ry[2] - dy_b, 0.0f) : 0.0f;
		rx[3] = rx[3] > 0.0f ? fmaxf(rx[3] - dx_l, 0.0f) : 0.0f;
		ry[3] = ry[3] > 0.0f ? fmaxf(ry[3] - dy_b, 0.0f) : 0.0f;
		motion_clamp_radii(out[2], out[3], rx, ry);
	}
}
