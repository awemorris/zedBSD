/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The size of a replaced box (CSS 2 §10.3.2 and §10.6.2, for <img>): the
 * width and height the style gives (the element's width and height
 * attributes are presentational hints in it; an svg's attributes are read
 * here when the style leaves a side auto), and for what neither
 * gives the image's own size, or the other side through the image's ratio.
 * max-width and max-height shrink it keeping the ratio.  An element with
 * no image and no size is empty.
 */

#include "layout/layout.h"
#include "pdf/pdf-pages.h"

/* The size of a <video> without a picture (HTML's default object size), and of an <audio> control bar. */
#define REPLACED_VIDEO_WIDTH	300
#define REPLACED_VIDEO_HEIGHT	150
#define REPLACED_AUDIO_WIDTH	300
#define REPLACED_AUDIO_HEIGHT	54

/* The greatest size a ratio gives a side, in layout units: a frame or a margin added to it still fits a layout_unit. */
#define REPLACED_MOST	((float)(1 << 30))

static unsigned replaced_contained(const struct layout_box *box, int *along);
static int replaced_attribute(const struct layout_box *box, const char *name, layout_unit *value);
static int replaced_canvas_size(const struct layout_box *box, int64_t *width, int64_t *height);
static int replaced_svg_nothing(const struct layout_box *box, const char *name, layout_unit *value);
static int replaced_svg_length(const struct layout_box *box, const struct vm_string *text, size_t index, layout_unit *value);
static float replaced_svg_side(const struct layout_box *box, int side);
static int replaced_svg_void(const struct layout_box *box, int side);
static int replaced_svg_sides(const struct layout_box *box, layout_unit *width, layout_unit *height);
static int replaced_length(const struct css_length *length, layout_unit containing, layout_unit *value);
static layout_unit replaced_content_size(const struct layout_box *box, layout_unit size, int first, int second);
static int replaced_is_video(const struct layout_box *box);
static int replaced_is_audio(const struct layout_box *box);
static int replaced_is_svg(const struct layout_box *box);
static int replaced_flex_main(const struct layout_box *box);
static void replaced_limit_ratio(layout_unit *width, layout_unit *height, layout_unit min_width, layout_unit max_width, layout_unit min_height, layout_unit max_height, float shape);
static int64_t replaced_follow(int64_t side, int64_t to, int64_t from, float per);
static layout_unit replaced_units(float units);

/*
 * Sets a replaced box's content width and height within its containing block.
 *
 * Percentages are of containing_width; room is what a box that fills its
 * containing block takes (less where floats are beside it).
 * The box model is resolved already; height_definite distinguishes zero from auto.
 */
void
layout_replaced_size(
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit room,
	layout_unit containing_height,
	int height_definite)
{
	layout_unit natural_width;
	layout_unit natural_height;
	layout_unit width;
	layout_unit height;
	layout_unit min_width;
	layout_unit max_width;
	layout_unit min_height;
	layout_unit max_height;
	layout_unit frame_x;
	layout_unit frame_y;
	layout_unit box_width;
	layout_unit box_height;
	layout_unit min_box_width;
	layout_unit max_box_width;
	layout_unit min_box_height;
	layout_unit max_box_height;
	layout_unit limit_frame;
	int ratio_override;
	int has_ratio;
	int width_given;
	int height_given;
	int width_void;
	int height_void;
	int ratio;
	int video;
	int audio;
	int flex;
	int sideways;
	unsigned contained;
	int along;
	int pages;
	layout_unit rest;
	int svg;
	int svg_numbers;
	float var_width;
	float var_height;
	int svg_given;
	int svg_fills;
	layout_unit svg_width;
	layout_unit svg_height;
	float view_ratio;
	float view_shape;
	float view_inverse;
	int view_shaped;
	int view_kept;
	int canvas;
	int64_t canvas_width;
	int64_t canvas_height;
	layout_unit limit;
	float shape;
	const struct img_bitmap *picture;

	/* The image's own size, which gives the ratio too. */
	picture = box->image != NULL ? box->image : box->shape;
	natural_width = 0;
	natural_height = 0;
	has_ratio = 0;
	if (picture != NULL) {
		natural_width = layout_from_px((float)img_natural_width(picture) * box->style->zoom_eff / layout_image_density(box));
		natural_height = layout_from_px((float)img_natural_height(picture) * box->style->zoom_eff / layout_image_density(box));
		has_ratio = !picture->no_ratio;
	}

	/* A <video> without a picture yet has HTML's default object size. */
	video = replaced_is_video(box);
	if (box->image == NULL && video) {
		natural_width = layout_from_px((float)REPLACED_VIDEO_WIDTH * box->style->zoom_eff);
		natural_height = layout_from_px((float)REPLACED_VIDEO_HEIGHT * box->style->zoom_eff);
	}

	/* An <audio> with controls has the default audio player bar size and no aspect ratio. */
	audio = replaced_is_audio(box);
	if (box->image == NULL && audio) {
		natural_width = layout_from_px((float)REPLACED_AUDIO_WIDTH * box->style->zoom_eff);
		natural_height = layout_from_px((float)REPLACED_AUDIO_HEIGHT * box->style->zoom_eff);
	}

	/*
	 * A <canvas>'s natural size is its width and height attributes' (300 by
	 * 150 when absent), and gives the ratio, also when it shows a picture of
	 * another size over them (a bitmaprenderer's).
	 */
	canvas = layout_replaced_is_canvas(box);
	if (canvas && (box->image == NULL || box->image->has_natural)) {
		pages = replaced_canvas_size(box, &canvas_width, &canvas_height);
		if (pages) {
			/* A box of a document's pages is too large for float's 24 bits: it is zoomed in double, and held within the limit. */
			natural_width = wb_pdf_units((double)canvas_width * (double)box->style->zoom_eff);
			natural_height = wb_pdf_units((double)canvas_height * (double)box->style->zoom_eff);

			/*
			 * The viewer gives a width of a whole number of device pixels, which the sixty-fourths before the
			 * zoom only miss by a fraction: it is taken back to it, so that the box's edges cut no column of a
			 * page in part.
			 */
			natural_width = (natural_width + LAYOUT_UNIT / 2) / LAYOUT_UNIT * LAYOUT_UNIT;

			/* The height the viewer gives is a whole number of device pixels too: the zoom leaves it just past one. */
			rest = natural_height % LAYOUT_UNIT;
			if (rest <= (layout_unit)box->style->zoom_eff + 1)
				natural_height -= rest;
		} else {
			natural_width = (layout_unit)((float)canvas_width * box->style->zoom_eff);
			natural_height = (layout_unit)((float)canvas_height * box->style->zoom_eff);
		}
		box->natural_width = natural_width;
		box->natural_height = natural_height;
		has_ratio = 1;
	}

	/* An <iframe> or loaded <object>/<embed> without a decoded image has a natural size of 300 by 150, and no ratio. */
	if (picture == NULL && box->node != NULL && box->node->type == DOM_ELEMENT &&
	    ((((const struct dom_element *)box->node)->ns == DOM_NS_HTML &&
	    ((const struct dom_element *)box->node)->tag == DOM_TAG_IFRAME) ||
	    layout_element_loaded_object((const struct dom_element *)box->node) ||
	    layout_element_sized_embed((const struct dom_element *)box->node))) {
		natural_width = box->natural_width;
		natural_height = box->natural_height;
	}

	/* A form control's natural size is its text's, and has no ratio. */
	if (box->control != DOM_CONTROL_NONE) {
		natural_width = box->natural_width;
		natural_height = box->natural_height;
	}

	/* A broken image's natural size is 16px square; its 1:1 ratio does not override an explicit aspect-ratio. */
	if (box->image == NULL && box->broken != 0) {
		natural_width = box->natural_width;
		natural_height = box->natural_height;
		if (box->style->aspect_ratio <= 0.0f)
			has_ratio = 1;
	}

	/* In a vertical domain's logical coordinates the picture's width is the block size. */
	sideways = layout_replaced_sideways(box);
	if (sideways) {
		limit = natural_width;
		natural_width = natural_height;
		natural_height = limit;
	}

	/* The width: the style's (less the frame when it sizes the border box), or the attribute's. */
	width = 0;
	width_given = replaced_length(&box->style->width, containing_width, &width);

	/* A percentage width has no basis while the content is measured in a very wide room: it is auto there. */
	if (containing_width >= LAYOUT_MEASURE_ROOM && css_length_relative(&box->style->width))
		width_given = 0;
	if (width_given) {
		width = replaced_content_size(box, width, CSS_LEFT, CSS_RIGHT);
	} else if (box->style->width.unit == CSS_UNIT_STRETCH && containing_width < LAYOUT_MEASURE_ROOM) {
		width = layout_stretch_width(box, room);
		width_given = 1;
	}

	/* An svg's attribute is a hint in the style, which a later auto leaves for the ratio or the natural size; only one of nothing (or less) holds the side here. */
	if (!width_given && !css_length_relative(&box->style->width) && replaced_is_svg(box))
		width_given = replaced_svg_nothing(box, sideways ? "height" : "width", &width);
	width_void = 0;
	if (!width_given)
		width_void = replaced_svg_void(box, sideways ? 1 : 0);

	/* A standalone SVG document's root <svg> without an explicit width fills the viewport. */
	if (!width_given && box->parent == NULL && replaced_is_svg(box) && containing_width < LAYOUT_MEASURE_ROOM) {
		width = replaced_content_size(box, containing_width, CSS_LEFT, CSS_RIGHT);
		width_given = 1;
	}

	/* The height: the style's (a percentage or stretch only with a definite containing height), or the attribute's. */
	height = 0;
	height_given = 0;
	if (box->style->height.unit == CSS_UNIT_PX ||
	    (css_length_relative(&box->style->height) && height_definite)) {
		height_given = replaced_length(&box->style->height, containing_height, &height);
		if (height_given)
			height = replaced_content_size(box, height, CSS_TOP, CSS_BOTTOM);
	} else if (box->style->height.unit == CSS_UNIT_STRETCH && height_definite) {
		height = layout_stretch_height(box, containing_height);
		height_given = 1;
	}

	/* The same for an svg's height. */
	if (!height_given && !css_length_relative(&box->style->height) && replaced_is_svg(box))
		height_given = replaced_svg_nothing(box, sideways ? "width" : "height", &height);
	height_void = 0;
	if (!height_given)
		height_void = replaced_svg_void(box, sideways ? 0 : 1);

	/* A standalone SVG document's root <svg> without an explicit height fills the viewport. */
	if (!height_given && box->parent == NULL && replaced_is_svg(box) && height_definite) {
		height = replaced_content_size(box, containing_height, CSS_TOP, CSS_BOTTOM);
		height_given = 1;
	}

	/*
	 * A number an svg's width or height attribute gives through var() is part of its natural size, and the ratio comes from
	 * the two sides (with one side, from its viewBox).  A picture that fills its room while a side is unresolved stays one.
	 */
	svg_given = 0;
	svg_width = 0;
	svg_height = 0;
	svg_numbers = 0;
	svg_fills = 0;
	view_shaped = 0;
	view_ratio = 0.0f;
	svg = replaced_is_svg(box);
	if (svg) {
		var_width = replaced_svg_side(box, 0);
		var_height = replaced_svg_side(box, 1);
		svg_numbers = var_width > 0.0f || var_height > 0.0f;
	}
	if (svg_numbers) {
		svg_given = replaced_svg_sides(box, &svg_width, &svg_height);
		if (!svg_given)
			svg_fills = layout_replaced_fills(box);

		/* In a vertical domain's logical coordinates the attributes' width is the block size. */
		if (sideways) {
			limit = svg_width;
			svg_width = svg_height;
			svg_height = limit;
		}

		/* A side that has a value is that natural side, and no longer nothing. */
		if (svg_width > 0) {
			natural_width = svg_width;
			if (!svg_fills)
				width_void = 0;
		}
		if (svg_height > 0) {
			natural_height = svg_height;
			if (!svg_fills)
				height_void = 0;
		}
		has_ratio = 0;

		/* The ratio the viewBox gives a side that has no value of its own, in logical coordinates. */
		if (picture != NULL && picture->view_ratio > 0.0f)
			view_ratio = picture->view_ratio;
		if (sideways && view_ratio > 0.0f)
			view_ratio = 1.0f / view_ratio;

		/* The ratio is the two sides', or the viewBox's when one side alone has a value. */
		if (svg_given && svg_width > 0 && svg_height > 0) {
			has_ratio = 1;
		} else if (svg_given && view_ratio > 0.0f) {
			if (svg_width > 0)
				natural_height = replaced_units((float)natural_width / view_ratio);
			else
				natural_width = replaced_units((float)natural_height * view_ratio);
			has_ratio = 1;
			view_shaped = 1;
		}
	}

	/*
	 * Size containment puts contain-intrinsic-size, or nothing, in place of the natural size, and leaves no ratio; a
	 * canvas with both attributes keeps the one they give, as a preferred aspect ratio.
	 */
	along = 0;
	contained = replaced_contained(box, &along);
	if (contained != 0U && !svg_given) {
		/* A picture with a ratio and no size keeps the default object size on a side that is not contained. */
		if (picture != NULL && picture->view_ratio > 0.0f) {
			natural_width = layout_from_px((float)(sideways ? REPLACED_VIDEO_HEIGHT : REPLACED_VIDEO_WIDTH) * box->style->zoom_eff);
			natural_height = layout_from_px((float)(sideways ? REPLACED_VIDEO_WIDTH : REPLACED_VIDEO_HEIGHT) * box->style->zoom_eff);
		}
		/* A contained width is what stands for the content's. */
		if ((contained & 1U) != 0U)
			natural_width = layout_contained_size(box, 0);

		/* So is a contained height. */
		if ((contained & 2U) != 0U)
			natural_height = layout_contained_size(box, 1);

		/* The attributes of a canvas still give a ratio, which the inline side carries to the other. */
		has_ratio = 0;
		if (canvas && canvas_width > 0 && canvas_height > 0 && replaced_attribute(box, "width", &limit) && replaced_attribute(box, "height", &limit)) {
			view_ratio = (float)canvas_width / (float)canvas_height;
			if (sideways)
				view_ratio = 1.0f / view_ratio;
			view_shaped = 1;
			if (along == 0)
				natural_height = replaced_units((float)natural_width / view_ratio);
			else
				natural_width = replaced_units((float)natural_height * view_ratio);
		}
	}

	/*
	 * An aspect-ratio replaces the image's own ratio (auto keeps the image's
	 * when it has one).  It relates the box-sizing boxes, so under border-box
	 * the frame is part of both sides.
	 */
	ratio_override = 0;
	frame_x = 0;
	frame_y = 0;

	/* A var() side that gave nothing leaves the viewBox's ratio, which auto keeps too. */
	view_kept = box->style->aspect_auto && !svg_given && view_ratio > 0.0f;
	if (box->style->aspect_ratio > 0.0f && !view_kept && (!box->style->aspect_auto || !has_ratio || natural_width <= 0 || natural_height <= 0)) {
		ratio_override = 1;
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER && !box->style->aspect_auto) {
			frame_x = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
			frame_y = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		}
	}
	if (!ratio_override && (natural_width <= 0 || natural_height <= 0))
		has_ratio = 0;

	/* An svg's side whose attribute is a var() of nothing is nothing, unless the other side gives it through a ratio. */
	ratio = ratio_override || has_ratio || layout_replaced_fills(box);

	/*
	 * Beside a number a var() gave the width in horizontal writing (the height in vertical), the other side whose var()
	 * gave nothing is only auto where a ratio gives it.
	 */
	if (svg_given && ratio) {
		width_void = 0;
		height_void = 0;
	}
	if (width_void && !ratio)
		width_given = 1;
	if (height_void && !ratio)
		height_given = 1;

	/*
	 * Where one side of such an svg is left to a var() that gave nothing and the style sizes the other, the limits still
	 * carry the one to the other through the viewBox's ratio.
	 */
	if (svg_numbers && !svg_given && !ratio_override && !has_ratio && view_ratio > 0.0f && width_given != height_given) {
		has_ratio = 1;
		view_shaped = 1;
	}

	/* In standards mode, a broken image with only one explicit side ignores it and stays 16px square. */
	if (box->image == NULL && box->broken == 1 && !ratio_override && width_given != height_given) {
		width_given = 0;
		height_given = 0;
	}

	/* What is not given comes from the other side through the ratio, or from the image. */
	if (width_given && !height_given) {
		height = natural_height;
		if (ratio_override) {
			height = replaced_units((float)(width + frame_x) / box->style->aspect_ratio) - frame_y;
		} else if (view_shaped) {
			/* The viewBox's own ratio: the natural sides are rounded to whole units, which a large size would carry. */
			height = replaced_units((float)width / view_ratio);
		} else if (has_ratio) {
			height = (layout_unit)((int64_t)width * natural_height / natural_width);
		} else if (layout_replaced_fills(box)) {
			height = replaced_units(sideways ? (float)width * picture->view_ratio : (float)width / picture->view_ratio);
		} else if (width == 0 && replaced_is_svg(box) && box->image != NULL && !box->image->no_ratio) {
			height = 0;
		}
	} else if (height_given && !width_given) {
		width = natural_width;
		if (ratio_override) {
			width = replaced_units((float)(height + frame_y) * box->style->aspect_ratio) - frame_x;
		} else if (view_shaped) {
			width = replaced_units((float)height * view_ratio);
		} else if (has_ratio) {
			width = (layout_unit)((int64_t)height * natural_width / natural_height);
		} else if (layout_replaced_fills(box)) {
			width = replaced_units(sideways ? (float)height / picture->view_ratio : (float)height * picture->view_ratio);
		} else if (height == 0 && replaced_is_svg(box) && box->image != NULL && !box->image->no_ratio) {
			width = 0;
		}
	} else if (!width_given && !height_given) {
		width = natural_width;
		height = natural_height;
		if (ratio_override && svg_given) {
			/* The side the attributes give stays and the other follows it through the ratio. */
			if (svg_width > 0) {
				height = replaced_units(((float)width + (float)frame_x) / box->style->aspect_ratio) - frame_y;
			} else {
				width = replaced_units(((float)height + (float)frame_y) * box->style->aspect_ratio) - frame_x;
			}
		} else if (ratio_override) {
			/* The natural height (or the default one) stays and the width follows it; an explicit ratio with a bare image keeps the image's width instead. */
			if (natural_height <= 0)
				height = layout_from_px(150.0f * box->style->zoom_eff);
			width = replaced_units((float)(height + frame_y) * box->style->aspect_ratio) - frame_x;
			if (picture != NULL && !box->style->aspect_auto && frame_x == 0 && frame_y == 0) {
				width = natural_width;
				height = (layout_unit)((float)width / box->style->aspect_ratio);
			}
		}

		/* An svg with only a viewBox or an explicit aspect-ratio and no explicit size has a ratio only: it fills its containing block's width, and measures as zero. */
		if (width_void || height_void) {
			width = 0;
			height = 0;
		} else if (layout_replaced_fills(box)) {
			width = 0;
			if (containing_width >= LAYOUT_MEASURE_ROOM && css_length_relative(&box->style->width))
				width = layout_from_px((float)REPLACED_VIDEO_WIDTH * box->style->zoom_eff);
			else if (containing_width < LAYOUT_MEASURE_ROOM)
				width = room - box->margin[CSS_LEFT] - box->margin[CSS_RIGHT] - box->border[CSS_LEFT] - box->padding[CSS_LEFT] -
				    box->padding[CSS_RIGHT] - box->border[CSS_RIGHT];
			if (width < 0)
				width = 0;
			if (ratio_override)
				height = (layout_unit)((float)(width + frame_x) / box->style->aspect_ratio) - frame_y;
			else
				height = (layout_unit)(sideways ? (float)width * picture->view_ratio : (float)width / picture->view_ratio);
		}
	}

	/* The limits (a percentage height limit only with a definite containing height). */
	min_width = 0;
	max_width = -1;
	min_height = 0;
	max_height = -1;
	if (!replaced_length(&box->style->min_width, containing_width, &min_width))
		min_width = 0;
	if (!replaced_length(&box->style->max_width, containing_width, &max_width))
		max_width = -1;

	/* A percentage width limit has no basis while the content is measured in a very wide room: it is no limit. */
	if (containing_width >= LAYOUT_MEASURE_ROOM) {
		if (css_length_relative(&box->style->min_width))
			min_width = 0;
		if (css_length_relative(&box->style->max_width))
			max_width = -1;
	}
	if (box->style->min_height.unit == CSS_UNIT_PX ||
	    (css_length_relative(&box->style->min_height) && height_definite)) {
		if (!replaced_length(&box->style->min_height, containing_height, &min_height))
			min_height = 0;
	}
	if (box->style->max_height.unit == CSS_UNIT_PX ||
	    (css_length_relative(&box->style->max_height) && height_definite)) {
		if (!replaced_length(&box->style->max_height, containing_height, &max_height))
			max_height = -1;
	}

	/* A border-box height limit includes the frame that the content height does not. */
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER) {
		limit_frame = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		if (min_height > 0) {
			min_height -= limit_frame;
			if (min_height < 0)
				min_height = 0;
		}
		if (max_height >= 0) {
			max_height -= limit_frame;
			if (max_height < 0)
				max_height = 0;
		}
	}
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER) {
		limit_frame = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		if (min_width > 0) {
			min_width -= limit_frame;
			if (min_width < 0)
				min_width = 0;
		}
		if (max_width >= 0) {
			max_width -= limit_frame;
			if (max_width < 0)
				max_width = 0;
		}
	}
	/* Stretch limits resolve directly to content-box sizes regardless of box-sizing. */
	if (box->style->min_width.unit == CSS_UNIT_STRETCH && containing_width < LAYOUT_MEASURE_ROOM)
		min_width = layout_stretch_width(box, room);
	if (box->style->max_width.unit == CSS_UNIT_STRETCH && containing_width < LAYOUT_MEASURE_ROOM)
		max_width = layout_stretch_width(box, room);
	if (box->style->min_height.unit == CSS_UNIT_STRETCH && height_definite)
		min_height = layout_stretch_height(box, containing_height);
	if (box->style->max_height.unit == CSS_UNIT_STRETCH && height_definite)
		max_height = layout_stretch_height(box, containing_height);

	/*
	 * A limit that is a width of the content is the picture's own, or the one its ratio gives from the height it has within the
	 * limits of that; so is one that is a height, from the width.
	 */
	if (natural_width > 0 && natural_height > 0 && !ratio_override && !svg_numbers && !layout_replaced_fills(box)) {
		limit = height_given ? height : natural_height;
		if (max_height >= 0 && limit > max_height)
			limit = max_height;
		if (limit < min_height)
			limit = min_height;
		limit = has_ratio ? (layout_unit)((int64_t)limit * natural_width / natural_height) : natural_width;
		if (layout_length_keyword(&box->style->min_width))
			min_width = limit;
		if (layout_length_keyword(&box->style->max_width))
			max_width = limit;

		/* Down, from the width it has. */
		limit = width_given ? width : natural_width;
		if (max_width >= 0 && limit > max_width)
			limit = max_width;
		if (limit < min_width)
			limit = min_width;
		limit = has_ratio ? (layout_unit)((int64_t)limit * natural_height / natural_width) : natural_height;
		if (layout_length_keyword(&box->style->min_height))
			min_height = limit;
		if (layout_length_keyword(&box->style->max_height))
			max_height = limit;
	}

	/* A minimum wins over a smaller maximum. */
	if (max_width >= 0 && max_width < min_width)
		max_width = min_width;
	if (max_height >= 0 && max_height < min_height)
		max_height = min_height;

	/* One with a ratio only that has no room, or no size, starts from what its minimums ask for. */
	if (!width_given && !height_given && width == 0 && layout_replaced_fills(box) && (min_width > 0 || min_height > 0)) {
		shape = box->style->aspect_ratio;
		if (!ratio_override)
			shape = sideways ? 1.0f / picture->view_ratio : picture->view_ratio;
		width = (layout_unit)((float)(min_height + frame_y) * shape) - frame_x;
		if (width < min_width)
			width = min_width;
		height = (layout_unit)((float)(width + frame_x) / shape) - frame_y;
	}

	/* The limits follow an explicit aspect-ratio or a viewBox's ratio directly rather than rounded sides. */
	view_shape = 0.0f;
	view_inverse = 0.0f;
	if (ratio_override) {
		view_shape = box->style->aspect_ratio;
		view_inverse = 1.0f / view_shape;
	} else if (view_shaped) {
		view_shape = view_ratio;
		view_inverse = 1.0f / view_ratio;
	}

	/*
	 * Transfers constraints in the box-sizing space: under border-box with an
	 * explicit aspect-ratio, frame_x and frame_y include border and padding so
	 * the ratio is preserved on border-box dimensions.
	 */
	box_width = width + frame_x;
	box_height = height + frame_y;
	min_box_width = min_width + frame_x;
	max_box_width = max_width >= 0 ? max_width + frame_x : -1;
	min_box_height = min_height + frame_y;
	max_box_height = max_height >= 0 ? max_height + frame_y : -1;

	/*
	 * Both sides auto with a ratio: the limits keep the ratio where they can
	 * (a flex item's limits along the main axis come later, from the flex
	 * layout, and do not size it here).
	 */
	if (!width_given && !height_given && (has_ratio || ratio_override) && box_width > 0 && box_height > 0) {
		flex = replaced_flex_main(box);
		if (flex == 1) {
			min_box_width = 0;
			max_box_width = -1;
		} else if (flex == 2) {
			min_box_height = 0;
			max_box_height = -1;
		}
		replaced_limit_ratio(&box_width, &box_height, min_box_width, max_box_width, min_box_height, max_box_height, view_shape);
	} else {
		/* max-width shrinks a wider box, and its height with it when that was not given. */
		if (max_box_width >= 0 && box_width > max_box_width) {
			if (!height_given && box_width > 0 && (has_ratio || ratio_override))
				box_height = (layout_unit)replaced_follow(box_height, max_box_width, box_width, view_inverse);
			box_width = max_box_width;
		}

		/* max-height shrinks a taller box, and its width with it when that was not given. */
		if (max_box_height >= 0 && box_height > max_box_height) {
			if (!width_given && box_height > 0 && (has_ratio || ratio_override)) {
				box_width = (layout_unit)replaced_follow(box_width, max_box_height, box_height, view_shape);
				if (max_box_width >= 0 && box_width > max_box_width)
					box_width = max_box_width;
				if (box_width < min_box_width)
					box_width = min_box_width;
			}
			box_height = max_box_height;
		}

		/*
		 * The minimums hold each side, and carry the side that was not given along through the ratio; a side one minimum
		 * carries so still stops at its own maximum.
		 */
		if (box_width < min_box_width) {
			if (!height_given && box_width > 0 && (has_ratio || ratio_override)) {
				box_height = (layout_unit)replaced_follow(box_height, min_box_width, box_width, view_inverse);
				if (max_box_height >= 0 && box_height > max_box_height)
					box_height = max_box_height;
			}
			box_width = min_box_width;
		}
		if (box_height < min_box_height) {
			if (!width_given && box_height > 0 && (has_ratio || ratio_override))
				box_width = (layout_unit)replaced_follow(box_width, min_box_height, box_height, view_shape);
			else if (!width_given && box_height == 0 && !ratio_override && layout_replaced_fills(box))
				box_width = (layout_unit)((float)min_box_height * picture->view_ratio);
			box_height = min_box_height;

			/* The width that was not given stays within its own limits, the minimum last. */
			if (!width_given && max_box_width >= 0 && box_width > max_box_width)
				box_width = max_box_width;
			if (!width_given && box_width < min_box_width)
				box_width = min_box_width;
		}
	}

	/* Converts the constrained dimensions back from box-sizing space to content space. */
	width = box_width - frame_x;
	height = box_height - frame_y;

	/* No side is negative. */
	if (width < 0)
		width = 0;

	/* The final used height cannot be negative either. */
	if (height < 0)
		height = 0;

	/* Publishes both final used content dimensions after all limits were resolved. */
	box->width = width;
	box->height = height;

	/* Succeeded: the existing box now holds its resolved content dimensions. */
	return;
}

/* Reads leading attribute digits as pixels (an svg's as an SVG length), reporting absence when no initial digit exists. */
static int
replaced_attribute(
	const struct layout_box *box,
	const char *name,
	layout_unit *value)
{
	const struct dom_element *element;
	const struct dom_attribute *attribute;
	const struct vm_string *text;
	uint16_t unit;
	size_t index;
	int64_t number;
	int negative;
	int same;

	/* The element's attribute of that name. */
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;

	/* Searches only actual no-namespace attributes on the native element. */
	element = (const struct dom_element *)box->node;
	attribute = NULL;
	for (index = 0; index < element->attribute_count; index++) {
		same = vm_string_equal_ascii(element->attributes[index].name, name);
		if (same && element->attributes[index].ns == DOM_NS_NONE) {
			attribute = &element->attributes[index];
			break;
		}
	}

	/* No attribute gives no size. */
	if (attribute == NULL)
		return 0;

	/* ASCII white space before the number is skipped (the same set an SVG length allows after it). */
	text = attribute->value;
	index = 0;
	unit = 0;
	while (index < text->length) {
		unit = vm_string_at(text, index);
		if (unit != 0x20U &&
		    unit != 0x09U &&
		    unit != 0x0aU &&
		    unit != 0x0cU &&
		    unit != 0x0dU)
			break;
		index++;
	}

	/* An svg's width and height are lengths with units, not HTML dimensions. */
	if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG)
		return replaced_svg_length(box, text, index, value);

	/* A canvas's are non-negative integers: a sign may come first, but a minus only before zero. */
	negative = 0;
	if (index < text->length && (unit == '+' || unit == '-') && layout_replaced_is_canvas(box)) {
		negative = unit == '-';
		index++;
		unit = index < text->length ? vm_string_at(text, index) : 0;
	}

	/* A value that starts with no digit gives no size. */
	if (index >= text->length ||
	    unit < '0' ||
	    unit > '9')
		return 0;

	/* The digits, up to a size no page needs. */
	number = 0;
	while (index < text->length) {
		unit = vm_string_at(text, index);
		if (unit < '0' || unit > '9')
			break;

		/* Accumulates digits only while the existing bounded pixel cap still permits growth. */
		if (number < 1000000)
			number = number * 10 + (unit - '0');
		index++;
	}

	/* Below zero is no size. */
	if (negative && number != 0)
		return 0;

	/* Succeeded: the attribute's pixels. */
	*value = (layout_unit)(number * LAYOUT_UNIT);
	return 1;
}

/* Tells whether an svg's attribute of a name gives a size of nothing (a negative one is nothing too), and then sets the value to 0. */
static int
replaced_svg_nothing(
	const struct layout_box *box,
	const char *name,
	layout_unit *value)
{
	layout_unit pixels;
	int given;

	/* Only a length of the attribute's own. */
	pixels = 0;
	given = replaced_attribute(box, name, &pixels);
	if (!given || pixels > 0)
		return 0;

	/* The side is nothing. */
	*value = 0;
	return 1;
}

/*
 * Finds a canvas's natural size before the zoom: its width and height attributes' (300 by 150 when absent), or,
 * for the box of all the pages of a PDF document, the size its document holds (which the attributes cannot);
 * reports 1 for the latter.
 */
static int
replaced_canvas_size(
	const struct layout_box *box,
	int64_t *width,
	int64_t *height)
{
	const struct dom_element *element;
	const struct dom_document *document;
	layout_unit given_width;
	layout_unit given_height;

	/* The box that stands for all the pages of its document. */
	element = (const struct dom_element *)box->node;
	document = element->node.document;
	if (document->pdf_box == element) {
		*width = document->pdf_box_width;
		*height = document->pdf_box_height;
		return 1;
	}

	/* An ordinary canvas's attributes. */
	given_width = (layout_unit)REPLACED_VIDEO_WIDTH * LAYOUT_UNIT;
	given_height = (layout_unit)REPLACED_VIDEO_HEIGHT * LAYOUT_UNIT;
	replaced_attribute(box, "width", &given_width);
	replaced_attribute(box, "height", &given_height);
	*width = given_width;
	*height = given_height;

	/* Succeeded: not the box of a document's pages. */
	return 0;
}

/*
 * Reads an SVG length from index: a number with an optional unit, em and ex
 * by the element's font size.  A percentage, a unit that needs the root or
 * the viewport, or anything else after the number gives no size.
 */
static int
replaced_svg_length(
	const struct layout_box *box,
	const struct vm_string *text,
	size_t index,
	layout_unit *value)
{
	static const char names[][3] = { "", "px", "in", "cm", "mm", "pt", "pc", "q", "em", "ex" };
	static const float sizes[] = { 1.0f, 1.0f, 96.0f, 96.0f / 2.54f, 96.0f / 25.4f, 96.0f / 72.0f, 16.0f, 96.0f / 101.6f };
	char name[3];
	double number;
	double scale;
	size_t digits;
	size_t at;
	size_t length;
	float size;
	int negative;
	int exponent;
	int sign;
	uint16_t unit;

	/* The sign, the digits before the point, and those after it (a point with no digit after it ends the number). */
	negative = index < text->length && vm_string_at(text, index) == '-';
	if (index < text->length && (vm_string_at(text, index) == '-' || vm_string_at(text, index) == '+'))
		index++;
	number = 0.0;
	digits = 0;
	for (; index < text->length && (unit = vm_string_at(text, index)) >= '0' && unit <= '9'; index++, digits++)
		number = number * 10.0 + (unit - '0');
	if (index + 1U < text->length && vm_string_at(text, index) == '.' &&
	    vm_string_at(text, index + 1U) >= '0' && vm_string_at(text, index + 1U) <= '9') {
		scale = 0.1;
		for (index++; index < text->length && (unit = vm_string_at(text, index)) >= '0' && unit <= '9'; index++, digits++) {
			number += (unit - '0') * scale;
			scale *= 0.1;
		}
	}
	if (digits == 0)
		return 0;

	/* An exponent only when a digit follows the e and its sign (4em is ems). */
	at = index + 1U;
	sign = at < text->length && vm_string_at(text, at) == '-' ? -1 : 1;
	if (at < text->length && (vm_string_at(text, at) == '-' || vm_string_at(text, at) == '+'))
		at++;
	if (index < text->length && (vm_string_at(text, index) | 0x20U) == 'e' &&
	    at < text->length && vm_string_at(text, at) >= '0' && vm_string_at(text, at) <= '9') {
		exponent = 0;
		for (index = at; index < text->length && (unit = vm_string_at(text, index)) >= '0' && unit <= '9'; index++) {
			if (exponent < 100)
				exponent = exponent * 10 + (unit - '0');
		}
		for (; exponent > 0 && number > 0.0 && number < 1e9; exponent--)
			number = sign > 0 ? number * 10.0 : number / 10.0;
	}

	/* The unit's letters in lower case, then only spaces. */
	length = 0;
	while (index < text->length && length < 3U && ((unit = vm_string_at(text, index) | 0x20U) >= 'a' && unit <= 'z')) {
		name[length++] = (char)unit;
		index++;
	}
	for (; index < text->length; index++) {
		unit = vm_string_at(text, index);
		if (unit != 0x20U && unit != 0x09U && unit != 0x0aU && unit != 0x0cU && unit != 0x0dU)
			return 0;
	}
	if (length > 2U)
		return 0;
	while (length < 3U)
		name[length++] = '\0';

	/* The unit's size in pixels (absolute ones zoomed, ems already in the font size). */
	size = -1.0f;
	for (at = 0; at < sizeof(names) / sizeof(names[0]); at++) {
		if (name[0] != names[at][0] || name[1] != names[at][1])
			continue;
		if (at < sizeof(sizes) / sizeof(sizes[0]))
			size = sizes[at] * box->style->zoom_eff;
		else
			size = names[at][1] == 'm' ? box->style->font_size : box->style->font_size * 0.5f;
	}
	if (size < 0.0f)
		return 0;

	/* A negative length is no room, and no page needs more than a million pixels. */
	if (negative)
		number = 0.0;
	if (number > 1000000.0)
		number = 1000000.0;

	/* Succeeded: the attribute's pixels. */
	*value = layout_from_px((float)number * size);
	return 1;
}

/*
 * Gives what a var() gave an svg's width or height attribute (side 0 or 1) as css_style.svg_side says it, but nothing for a
 * length the attribute's presentational hint still holds: that one is a CSS size like any other attribute's.
 */
static float
replaced_svg_side(
	const struct layout_box *box,
	int side)
{
	float value;
	int hinted;

	/* A number, nothing and no var() are what they are. */
	value = box->style->svg_side[side];
	hinted = box->style->svg_side_hinted & (1 << side);
	if (value > 0.0f && hinted != 0)
		return 0.0f;

	/* Succeeded: what a later value left to the attribute is its own size. */
	return value;
}

/* Tells whether an svg's width or height attribute (side 0 or 1) holds a var() reference, as the cascade found. */
static int
replaced_svg_void(
	const struct layout_box *box,
	int side)
{
	float value;
	int svg;

	/* Only an <svg> has it. */
	svg = replaced_is_svg(box);
	if (!svg)
		return 0;

	/* Succeeded: the attribute waits for var(), whatever it gave. */
	value = replaced_svg_side(box, side);
	return value != 0.0f;
}

/*
 * Gives the pixels an svg's width and height attributes give it, 0 for none, with a number a var() gave standing for its
 * attribute.  Reports 1 when a side has a value and no side is a var() that gave nothing, except the block-axis side (the
 * height in horizontal writing, the width in vertical) beside an inline-axis side a var() gave a number.
 */
static int
replaced_svg_sides(
	const struct layout_box *box,
	layout_unit *width,
	layout_unit *height)
{
	static const char names[2][7] = { "width", "height" };
	const struct css_length *length;
	const struct css_style *physical;
	layout_unit sides[2];
	float number;
	size_t side;
	int unresolved;
	int horizontal;
	int leading;
	int numbered;
	int mode;

	/* The side whose number lets the other be auto where its var() gave nothing: the width in horizontal writing, else the height. */
	mode = layout_physical_mode(box);
	horizontal = mode == CSS_WRITING_HORIZONTAL_TB;
	leading = horizontal ? 0 : 1;
	numbered = replaced_svg_side(box, leading) > 0.0f;

	/* Each side in turn, in the attributes' order. */
	unresolved = 0;
	for (side = 0; side < 2U; side++) {
		sides[side] = 0;
		number = replaced_svg_side(box, (int)side);
		if (number > 0.0f) {
			/* The pixels a var() gave, held after the zoom within what no page needs. */
			number *= box->style->zoom_eff;
			if (number > 1000000.0f)
				number = 1000000.0f;
			sides[side] = layout_from_px(number);
			continue;
		}

		/* A reference that gave no pixels leaves the side unresolved, unless the style holds a length from it. */
		physical = box->style;
		if (box->physical_style != NULL)
			physical = box->physical_style;
		length = &physical->width;
		if (side == 1U)
			length = &physical->height;
		if (number < 0.0f && length->unit != CSS_UNIT_PX) {
			/* Beside a number for the leading side, the other side whose var() gave nothing is only auto. */
			if ((int)side == leading || !numbered)
				unresolved = 1;
			continue;
		}
		(void)replaced_attribute(box, names[side], &sides[side]);
	}

	/* Publishes what each side has. */
	*width = sides[0];
	*height = sides[1];

	/* Reports sides that cannot give a natural size. */
	if (unresolved)
		return 0;
	if (sides[0] <= 0 && sides[1] <= 0)
		return 0;

	/* Succeeded: the attributes give a natural size. */
	return 1;
}

/* Resolves pixels or a percentage with a known containing size, leaving other units unresolved. */
static int
replaced_length(
	const struct css_length *length,
	layout_unit containing,
	layout_unit *value)
{
	/* Pixels. */
	if (length->unit == CSS_UNIT_PX) {
		*value = layout_from_px(length->value);
		return 1;
	}

	/* A definite containing size can be exactly zero; height definiteness is checked by the caller. */
	if (css_length_relative(length) && containing >= 0) {
		*value = layout_length_percent(containing, length);
		return 1;
	}

	/* Succeeded: auto, none or an unresolved containing size supplies no explicit length. */
	return 0;
}

/*
 * Gives what a side becomes as the other goes from one size to another: by a ratio given as the side per unit of the other,
 * or, with none (0), by the sides' own.
 */
static int64_t
replaced_follow(
	int64_t side,
	int64_t to,
	int64_t from,
	float per)
{
	/* The ratio as it was given. */
	if (per > 0.0f)
		return replaced_units((float)to * per);

	/* Succeeded: the side scaled with the other. */
	return side * to / from;
}

/* Converts a size in layout units a ratio gave, held within what a layout_unit can hold (an extreme ratio goes far past it). */
static layout_unit
replaced_units(
	float units)
{
	/* What is no number is no size. */
	if (units != units)
		return 0;

	/* The bounds, then the size cut off to whole units. */
	if (units > REPLACED_MOST)
		return (layout_unit)REPLACED_MOST;
	if (units < -REPLACED_MOST)
		return -(layout_unit)REPLACED_MOST;

	/* Succeeded: the whole units. */
	return (layout_unit)units;
}

/* Removes both sides' borders and paddings from a border-box size without making it negative. */
static layout_unit
replaced_content_size(
	const struct layout_box *box,
	layout_unit size,
	int first,
	int second)
{
	layout_unit frame;

	/* A content-box size is the content's already. */
	if (box->style->box_sizing != CSS_BOX_SIZING_BORDER)
		return size;

	/* The frame of the two sides comes off. */
	frame = box->border[first] + box->padding[first] + box->padding[second] + box->border[second];
	size -= frame;
	if (size < 0)
		size = 0;

	/* Succeeded: reports the nonnegative used content dimension. */
	return size;
}

/* Tells whether a box is an HTML <video>'s. */
static int
replaced_is_video(
	const struct layout_box *box)
{
	const struct dom_element *element;

	/* An element's box. */
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_VIDEO;
}

/* Tells whether a box is an HTML <audio>'s. */
static int
replaced_is_audio(
	const struct layout_box *box)
{
	const struct dom_element *element;

	/* Only element boxes can belong to an HTML <audio>. */
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;

	/* Matches HTML <audio> elements. */
	element = (const struct dom_element *)box->node;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_AUDIO)
		return 1;

	/* Not an HTML <audio> element. */
	return 0;
}

/*
 * Tells whether a replaced box is laid out with its picture's width along the block axis: in the logical coordinates of
 * a vertical domain, as a box of it or as a horizontal item turned for it.
 */
int
layout_replaced_sideways(
	const struct layout_box *box)
{
	/* Physical coordinates. */
	if (box->physical_style == NULL)
		return 0;

	/* A turned horizontal item. */
	if (box->turned)
		return 1;

	/* A box of the domain whose own writing mode is vertical. */
	if (box->physical_style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 1;

	/* Succeeded: the picture stands as it is. */
	return 0;
}

/*
 * Tells which of a replaced box's natural sides size containment takes away (bit 0 the width, bit 1 the height), in the
 * coordinates the box is laid out in; along is the inline axis (0 across, 1 down).  A form control's size is its text's,
 * which layout_control_contain contains.
 */
static unsigned
replaced_contained(
	const struct layout_box *box,
	int *along)
{
	unsigned bits;

	/* A control has its own. */
	if (box->control != DOM_CONTROL_NONE)
		return 0;

	/* The inline axis is across, but for a box whose lines run down in the coordinates it is laid out in. */
	*along = box->turned || (box->physical_style == NULL && box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB);

	/* Both axes, or the inline one. */
	bits = layout_containment(box);
	if ((bits & 1U) != 0U)
		return 3U;
	if ((bits & 16U) == 0U)
		return 0;

	/* Succeeded: the side along the inline axis. */
	return 1U << *along;
}

/* Finds the width over height of a replaced box's picture or canvas (the ratio its height gives its width by). */
int
layout_replaced_ratio(
	const struct layout_box *box,
	float *ratio)
{
	layout_unit width;
	int64_t canvas_width;
	int64_t canvas_height;
	const struct img_bitmap *picture;
	int canvas;
	int sideways;

	/* A canvas showing a picture at another size than its own (a bitmaprenderer's) has the canvas's ratio. */
	picture = layout_replaced_picture(box);
	canvas = layout_replaced_is_canvas(box);
	if (canvas && picture != NULL && picture->has_natural)
		picture = NULL;

	/* A picture's own size (a width attribute sizes it by itself). */
	if (picture != NULL && picture->width > 0 && picture->height > 0) {
		width = 0;
		if (replaced_attribute(box, "width", &width) || picture->no_ratio)
			return 0;
		*ratio = (float)picture->width / (float)picture->height;
		sideways = layout_replaced_sideways(box);
		if (sideways)
			*ratio = 1.0f / *ratio;
		return 1;
	}

	/* A canvas's natural size. */
	if (picture == NULL && canvas) {
		(void)replaced_canvas_size(box, &canvas_width, &canvas_height);
		if (canvas_width <= 0 || canvas_height <= 0)
			return 0;
		*ratio = (float)canvas_width / (float)canvas_height;
		sideways = layout_replaced_sideways(box);
		if (sideways)
			*ratio = 1.0f / *ratio;
		return 1;
	}
	return 0;
}

/* Tells whether a box shows a picture that has a ratio but no size of its own (an inline <svg>, or a picture of one, with a viewBox or an aspect-ratio only), which fills the width it is given when its sizes are auto. */
int
layout_replaced_fills(
	const struct layout_box *box)
{
	layout_unit svg_width;
	layout_unit svg_height;
	int svg;
	int svg_given;
	float var_width;
	float var_height;
	const struct img_bitmap *picture;

	/* Only a replaced box that is no control. */
	if (!box->replaced || box->control != DOM_CONTROL_NONE)
		return 0;

	/* An svg whose attributes give it a natural size through var() has one. */
	svg = replaced_is_svg(box);
	if (svg) {
		var_width = replaced_svg_side(box, 0);
		var_height = replaced_svg_side(box, 1);
		if (var_width > 0.0f || var_height > 0.0f) {
			svg_given = replaced_svg_sides(box, &svg_width, &svg_height);
			if (svg_given)
				return 0;
		}
	}

	/* The ratio of a picture's viewBox, or an svg's own aspect-ratio with no natural size. */
	picture = layout_replaced_picture(box);
	if (picture != NULL && picture->view_ratio > 0.0f)
		return 1;
	return box->style->aspect_ratio > 0.0f && replaced_is_svg(box) &&
	    (!box->style->aspect_auto || box->image == NULL || box->image->no_ratio);
}

/* Tells whether a percentage width makes a box's narrowest width nothing: a picture, a frame or a control, but not a button or a check. */
int
layout_replaced_compressible(
	const struct layout_box *box)
{
	/* The controls that keep their natural size. */
	switch (box->control) {
	case DOM_CONTROL_BUTTON:
	case DOM_CONTROL_SUBMIT:
	case DOM_CONTROL_RESET:
	case DOM_CONTROL_CHECKBOX:
	case DOM_CONTROL_RADIO:
		return 0;
	default:
		break;
	}

	/* Any other replaced box. */
	return box->replaced;
}

/*
 * Tells whether a percentage of a replaced box's style makes its narrowest
 * width nothing: one of its width, or, of a box that is not a control, one
 * of its maximum.
 */
int
layout_replaced_compressed(
	const struct layout_box *box)
{
	int compressible;

	/* A box that is never narrower than its natural width. */
	compressible = layout_replaced_compressible(box);
	if (!compressible)
		return 0;

	/* The percentages that count. */
	if (css_length_relative(&box->style->width))
		return 1;
	return box->control == DOM_CONTROL_NONE && css_length_relative(&box->style->max_width);
}

/*
 * Finds the width that the percentages of a replaced box's widths are of.  In
 * the no room a narrowest width is measured in, a control that they do not
 * make nothing keeps the size it has without them: they have no basis, as in
 * the room of a max-content width.
 */
layout_unit
layout_replaced_basis(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit containing_width)
{
	int compressed;

	/* Only a control, as narrow as it goes. */
	if (box->control == DOM_CONTROL_NONE || containing_width != 0 || tree->narrowest_level == 0 || tree->measuring != tree->narrowest_level)
		return containing_width;
	compressed = layout_replaced_compressed(box);
	if (compressed)
		return containing_width;
	return LAYOUT_MEASURE_ROOM;
}

/* Tells whether a box is an HTML <canvas>'s. */
int
layout_replaced_is_canvas(
	const struct layout_box *box)
{
	const struct dom_element *element;

	/* An element's box. */
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_CANVAS;
}

/* Tells whether a box is an <svg>'s. */
static int
replaced_is_svg(
	const struct layout_box *box)
{
	const struct dom_element *element;

	/* An element's box. */
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	return element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG;
}

/*
 * Applies the minimum and maximum widths and heights (a maximum below 0 is
 * none) to a replaced box with a ratio whose width and height are both
 * auto, keeping the ratio unless two limits disagree.
 * https://www.w3.org/TR/CSS2/visudet.html#min-max-widths
 */
static void
replaced_limit_ratio(
	layout_unit *width,
	layout_unit *height,
	layout_unit min_width,
	layout_unit max_width,
	layout_unit min_height,
	layout_unit max_height,
	float shape)
{
	int64_t w;
	int64_t h;
	int64_t used_w;
	int64_t used_h;
	float inverse;
	int wide;
	int tall;
	int narrow;
	int short_;

	/* With a shape (width over height) given, a side follows the other by it; 0 follows by the sides' own ratio. */
	inverse = 0.0f;
	if (shape > 0.0f)
		inverse = 1.0f / shape;

	/* Where the size breaks the limits. */
	w = *width;
	h = *height;
	wide = max_width >= 0 && w > max_width;
	narrow = w < min_width;
	tall = max_height >= 0 && h > max_height;
	short_ = h < min_height;
	used_w = w;
	used_h = h;

	/* The cases of the table. */
	if (wide && tall) {
		if ((int64_t)max_width * h <= (int64_t)max_height * w) {
			used_w = max_width;
			used_h = replaced_follow(h, max_width, w, inverse);
			if (used_h < min_height)
				used_h = min_height;
		} else {
			used_h = max_height;
			used_w = replaced_follow(w, max_height, h, shape);
			if (used_w < min_width)
				used_w = min_width;
		}
	} else if (narrow && short_) {
		if ((int64_t)min_width * h <= (int64_t)min_height * w) {
			used_h = min_height;
			used_w = replaced_follow(w, min_height, h, shape);
			if (max_width >= 0 && used_w > max_width)
				used_w = max_width;
		} else {
			used_w = min_width;
			used_h = replaced_follow(h, min_width, w, inverse);
			if (max_height >= 0 && used_h > max_height)
				used_h = max_height;
		}
	} else if (narrow && tall) {
		used_w = min_width;
		used_h = max_height;
	} else if (wide && short_) {
		used_w = max_width;
		used_h = min_height;
	} else if (wide) {
		used_w = max_width;
		used_h = replaced_follow(h, max_width, w, inverse);
		if (used_h < min_height)
			used_h = min_height;
	} else if (narrow) {
		used_w = min_width;
		used_h = replaced_follow(h, min_width, w, inverse);
		if (max_height >= 0 && used_h > max_height)
			used_h = max_height;
	} else if (tall) {
		used_h = max_height;
		used_w = replaced_follow(w, max_height, h, shape);
		if (used_w < min_width)
			used_w = min_width;
	} else if (short_) {
		used_h = min_height;
		used_w = replaced_follow(w, min_height, h, shape);
		if (max_width >= 0 && used_w > max_width)
			used_w = max_width;
	}

	/* The used size. */
	*width = (layout_unit)used_w;
	*height = (layout_unit)used_h;
}

/* The main axis of a flex item: 1 for a row (its width), 2 for a column (its height), 0 for another box. */
static int
replaced_flex_main(
	const struct layout_box *box)
{
	const struct layout_box *parent;
	int column;

	/* A child of a flex container, unless the container has it apply its limits itself. */
	parent = box->parent;
	if (parent == NULL || box->own_limits || box->out_of_flow ||
	    (parent->style->display != CSS_DISPLAY_FLEX && parent->style->display != CSS_DISPLAY_INLINE_FLEX))
		return 0;

	/* Its direction against the writing mode. */
	column = parent->style->flex_direction == CSS_FLEX_COLUMN || parent->style->flex_direction == CSS_FLEX_COLUMN_REVERSE;
	if (parent->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		column = !column;
	return column ? 2 : 1;
}
