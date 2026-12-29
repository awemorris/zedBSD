/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text dump of a laid out tree: one line per box with its border box
 * in pixels, and one line per line box and text fragment.  The tests
 * compare it with golden files, and the Chrome comparison with Chrome's
 * element rectangles.
 */

#include "layout/layout.h"

static int dump_box(const struct layout_box *box, int depth, struct wb_buffer *out);
static void dump_indent(struct wb_buffer *out, int depth);
static void dump_lines(const struct layout_box *box, int depth, struct wb_buffer *out);
static int dump_out_of_flow(const struct layout_box *box, int depth, struct wb_buffer *out);
static void dump_shift(struct wb_buffer *out, const struct layout_fragment *fragment);
static void dump_pictures(const struct layout_box *box, struct wb_buffer *out);
static void dump_picture(struct wb_buffer *out, const char *name, const struct img_bitmap *image);
static void dump_deep_box(const struct layout_tree *tree, const struct layout_box *box, int depth, struct wb_buffer *out);

/* Whether the trees built from now on trace the operations laid on their boxes. */
static int dump_trace_on;

/* Whether the layout may use threads (layout_parallel_enable), and how many layouts of this thread are made on one thread whatever it may (layout_serial_enter). */
static int dump_parallel_on;
static PORTABLE_THREAD_LOCAL int dump_serial_depth;

/* The names of the box kinds, in enum layout_box_kind order. */
static const char *const dump_kinds[] = {
	"block",
	"anonymous",
	"inline",
	"text",
	"br",
	"replaced"
};

/* The names of the form controls' kinds, in enum dom_control_kind order. */
static const char *const dump_control_names[] = {
	"none",
	"text",
	"password",
	"button",
	"submit",
	"reset",
	"checkbox",
	"radio",
	"hidden",
	"textarea",
	"select",
	"range"
};

/*
 * Writes the layout tree as text.
 */
int
layout_dump(
	const struct layout_tree *tree,
	struct wb_buffer *out)
{
	int error;

	/* The viewport and the document height, then the boxes. */
	wb_buffer_printf(out, "viewport %.2f x %.2f, document height %.2f\n", (double)layout_to_px(tree->viewport_width),
	    (double)layout_to_px(tree->viewport_height), (double)layout_to_px(tree->document_height));
	if (tree->root == NULL)
		return 0;
	error = dump_box(tree->root, 0, out);
	if (error != 0)
		return error;

	/* Succeeded: the tree is written. */
	return 0;
}

/* Tells whether the trees built from now on trace their boxes' operations (layout_trace_operation). */
int
layout_trace_enabled(void)
{
	return portable_atomic_load(&dump_trace_on, PORTABLE_RELAXED);
}

/* Makes the trees built from now on trace their boxes' operations, or not. */
void
layout_trace_enable(
	int on)
{
	portable_atomic_store(&dump_trace_on, on != 0, PORTABLE_RELAXED);
}

/* Lets the layout use threads, or not (the page's parallel mode sets it). */
void
layout_parallel_enable(
	int on)
{
	portable_atomic_store(&dump_parallel_on, on != 0, PORTABLE_RELAXED);
}

/* Makes the layouts this thread builds from now on be made on one thread, whatever the mode is (until layout_serial_leave). */
void
layout_serial_enter(void)
{
	dump_serial_depth++;
}

/* Ends what the last layout_serial_enter began. */
void
layout_serial_leave(void)
{
	dump_serial_depth--;
}

/* Tells whether the layouts this thread builds are made on one thread whatever the mode is (threads are not allowed, or the layout is a whole one made for a comparison). */
int
layout_serial_forced(void)
{
	return dump_serial_depth > 0 || !portable_atomic_load(&dump_parallel_on, PORTABLE_RELAXED);
}

/*
 * Writes the layout tree as layout_dump does, then what the dump leaves out, one line to a box in tree order
 * (every box, the text and inline ones too): what the flex containers remember of it (whether the record of its
 * last layout holds, and what it was made under), the widths it kept from a measurement and what they were
 * measured under, what a later tree would take it by, and the hash of the operations laid on it.  Two trees laid
 * out the same way show the same text, so a difference is a difference in what the layout did, not only in what
 * it made.  Nothing in it is an address or the number of a build (a pass is counted from its tree's first).  The hashes of a record's style and of the box
 * it was made of are left out: they take the bytes of structs, padding included, which differ from one run to
 * the next.
 */
int
layout_dump_deep(
	const struct layout_tree *tree,
	struct wb_buffer *out)
{
	int error;

	/* What a dump shows. */
	error = layout_dump(tree, out);
	if (error != 0)
		return error;

	/* The tree's counts, then the boxes. */
	wb_buffer_printf(out, "deep memo_on %d pass %lld live %zu same %llu measured %llu stretch %llu reuse %llu/%llu/%llu\n", tree->memo_on,
	    (long long)(tree->memo_epoch - tree->serial * 4U), tree->memo_live, (unsigned long long)tree->memo_same,
	    (unsigned long long)tree->memo_measured, (unsigned long long)tree->memo_stretch, (unsigned long long)tree->reuse_roots,
	    (unsigned long long)tree->reuse_grafts, (unsigned long long)tree->reuse_boxes);
	if (tree->root != NULL)
		dump_deep_box(tree, tree->root, 0, out);

	/* Succeeded: the tree is written. */
	return 0;
}

/* Writes the line of a box for layout_dump_deep, and the boxes below it. */
static void
dump_deep_box(
	const struct layout_tree *tree,
	const struct layout_box *box,
	int depth,
	struct wb_buffer *out)
{
	const struct layout_memo *memo;
	const struct layout_memo_entry *entry;
	const struct layout_box *child;
	const struct layout_kept_width *kept;
	const struct css_length *sizes;
	int index;

	/* The box: its kind and its element's name. */
	dump_indent(out, depth);
	wb_buffer_append_string(out, dump_kinds[box->kind]);
	if (box->node != NULL && box->node->type == DOM_ELEMENT) {
		wb_buffer_append_string(out, " <");
		vm_string_to_utf8(((const struct dom_element *)box->node)->local_name, out);
		wb_buffer_append_string(out, ">");
	}

	/* The record a flex container keeps of its item. */
	memo = box->memo;
	if (memo == NULL) {
		wb_buffer_append_string(out, " memo -");
	} else {
		/* The pass, counted from the tree's first; a record made in another tree (grafted from it) tells only that. */
		wb_buffer_printf(out, " memo current %d entries %d", memo->current, memo->count);
		if (memo->epoch / 4U == tree->serial)
			wb_buffer_printf(out, " pass %lld", (long long)(memo->epoch - tree->serial * 4U));
		else
			wb_buffer_append_string(out, " pass other");
		wb_buffer_printf(out, " lead %d stale %d applied %d", memo->lead != NULL, memo->stale, memo->applied != NULL);
		entry = memo->last;
		if (entry != NULL) {
			wb_buffer_printf(out, " context %016llx h %d mt %d mb %d measured %d neutral %d hollow %d", (unsigned long long)entry->context, entry->out.height,
			    entry->out.margin[CSS_TOP], entry->out.margin[CSS_BOTTOM], entry->measured, entry->neutral, entry->hollow);
			wb_buffer_printf(out, " out %d %d base %d %d %u", entry->out.width, entry->out.height, entry->out.first_baseline,
			    entry->out.last_baseline, entry->out.baselines);
		}
	}

	/* The kept measurements, and what the min-content one was made under. */
	kept = &box->max_content[0];
	wb_buffer_printf(out, " max %d %d min %d %d box %d", kept->known, kept->width, box->min_content_known,
	    box->min_content, box->min_content_box);
	if (box->min_content_known) {
		sizes = box->min_content_sizes;
		for (index = 0; index < 5; index++)
			wb_buffer_printf(out, " s%d %d/%.3f/%.3f", index, (int)sizes[index].unit, (double)sizes[index].value, (double)sizes[index].offset);
		wb_buffer_printf(out, " sizing %d ratio %.4f containing %d definite %d indefinite %d", box->min_content_sizing,
		    (double)box->min_content_ratio, box->min_content_containing, box->min_content_definite, box->min_content_indefinite);
	}

	/* What a later tree would take it by; whether it is as a build of the tree laid it out (born) is told, not the number. */
	wb_buffer_printf(out, " reuse %d plain %d sealed %d escape %d oof %d skipped %d replayed %d w %d h %d inputs %x born %s",
	    box->reuse_recorded, box->reuse_plain, box->reuse_sealed, box->reuse_escape, box->reuse_oof, box->reuse_skipped, box->replayed,
	    box->reuse_width, box->reuse_height, box->reuse_inputs, box->born == tree->serial ? "this" : "other");

	/* The operations laid on it. */
	wb_buffer_printf(out, " trace %016llx\n", (unsigned long long)box->trace);
	if (depth >= LAYOUT_DEPTH_MAX)
		return;
	for (child = box->first_child; child != NULL; child = child->next)
		dump_deep_box(tree, child, depth + 1, out);
}

/* Writes a box and, below it, its lines or its children. */
static int
dump_box(
	const struct layout_box *box,
	int depth,
	struct wb_buffer *out)
{
	const struct dom_element *element;
	const struct layout_box *child;
	layout_unit width;
	layout_unit height;
	int error;

	/* Text and inline boxes are shown through the lines of their block. */
	if (box->kind == LAYOUT_TEXT || box->kind == LAYOUT_INLINE || box->kind == LAYOUT_LINE_BREAK)
		return 0;

	/* The box: its kind, its element's name and its border box. */
	dump_indent(out, depth);
	wb_buffer_append_string(out, dump_kinds[box->kind]);
	if (box->node != NULL && box->node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)box->node;
		wb_buffer_append_string(out, " <");
		vm_string_to_utf8(element->local_name, out);
		wb_buffer_append_string(out, ">");
	}

	/* The border box's position and size in pixels. */
	width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	wb_buffer_printf(out, " %.2f %.2f %.2f %.2f", (double)layout_to_px(box->x), (double)layout_to_px(box->y),
	    (double)layout_to_px(width), (double)layout_to_px(height));

	/* A replaced box's image, then the end of the line. */
	if (box->replaced && box->image != NULL)
		wb_buffer_printf(out, " image %dx%d", box->image->width, box->image->height);
	if (box->broken != 0)
		wb_buffer_append_string(out, " broken");
	if (box->control != DOM_CONTROL_NONE)
		wb_buffer_printf(out, " control %s", dump_control_names[box->control]);
	dump_pictures(box, out);
	wb_buffer_append_string(out, "\n");

	/* Its lines, and the boxes out of the flow among its inline content; or its children. */
	if (box->children_inline) {
		dump_lines(box, depth + 1, out);
		error = dump_out_of_flow(box, depth + 1, out);
		return error;
	}

	/* The child boxes, one level deeper. */
	for (child = box->first_child; child != NULL; child = child->next) {
		error = dump_box(child, depth + 1, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the box is written. */
	return 0;
}

/* Writes the pictures a box's style names by URL, as the box found them: its background's layers, its mask and its border image. */
static void
dump_pictures(
	const struct layout_box *box,
	struct wb_buffer *out)
{
	struct css_background_layer layer;
	struct css_mask_layer mask_layer;
	int layers;
	int index;

	/* A box without a style of its own names none. */
	if (box->style == NULL)
		return;

	/* The background's first layer is the box's own; the others are kept apart. */
	if (box->style->background_image != NULL)
		dump_picture(out, "background", box->background);
	layers = css_background_layer_count(box->style);
	for (index = 1; index < layers; index++) {
		css_background_layer(box->style, index, &layer);
		if (layer.image != NULL)
			dump_picture(out, "layer", box->background_layers != NULL ? box->background_layers[index] : NULL);
	}

	/* The mask (its first layer's picture, then those of the others) and the border image. */
	if (box->style->mask_image != NULL)
		dump_picture(out, "mask", box->mask);
	layers = css_mask_layer_count(box->style);
	for (index = 1; index < layers; index++) {
		css_mask_layer(box->style, index, &mask_layer);
		if (mask_layer.base.image != NULL)
			dump_picture(out, "mask-layer", box->mask_layers != NULL ? box->mask_layers[index] : NULL);
	}
	if (box->style->border_image != NULL && box->style->border_image->image != NULL)
		dump_picture(out, "border-image", box->border_image);
}

/* Writes one picture: its size, or a dash when the box found none (not there yet, or failed). */
static void
dump_picture(
	struct wb_buffer *out,
	const char *name,
	const struct img_bitmap *image)
{
	if (image == NULL)
		wb_buffer_printf(out, " %s -", name);
	else
		wb_buffer_printf(out, " %s %dx%d", name, image->width, image->height);
}

/* Writes two spaces a level. */
static void
dump_indent(
	struct wb_buffer *out,
	int depth)
{
	int level;

	/* The indentation. */
	for (level = 0; level < depth; level++)
		wb_buffer_append_string(out, "  ");
}

/* Writes a block's lines and their fragments, in absolute pixels. */
static void
dump_lines(
	const struct layout_box *box,
	int depth,
	struct wb_buffer *out)
{
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	layout_unit left;
	layout_unit top;
	size_t index;
	size_t item;

	/* The content box's origin. */
	left = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	top = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];

	/* Each line, then each fragment on it. */
	for (index = 0; index < box->line_count; index++) {
		line = &box->lines[index];
		dump_indent(out, depth);

		/* The vertical line reports its physical width; a horizontal line reports height. */
		if (box->vertical_inline) {
			wb_buffer_printf(out, "vertical line %.2f %.2f width %.2f\n", (double)layout_to_px(left + line->y),
			    (double)layout_to_px(top + line->left), (double)layout_to_px(line->height));
		} else {
			wb_buffer_printf(out, "line %.2f %.2f height %.2f baseline %.2f\n", (double)layout_to_px(left + line->left),
			    (double)layout_to_px(top + line->y), (double)layout_to_px(line->height),
			    (double)layout_to_px(top + line->y + line->baseline));
		}
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];
			dump_indent(out, depth + 1);

			/* An inline replaced box: its margin box's place and size. */
			if (fragment->box->kind == LAYOUT_REPLACED) {
				wb_buffer_printf(out, "replaced %.2f w %.2f h %.2f", (double)layout_to_px(left + line->left + fragment->x),
				    (double)layout_to_px(fragment->width), (double)layout_to_px(fragment->ascent));
				if (fragment->box->image != NULL)
					wb_buffer_printf(out, " image %dx%d", fragment->box->image->width, fragment->box->image->height);
				if (fragment->box->broken != 0)
					wb_buffer_append_string(out, " broken");
				if (fragment->box->control != DOM_CONTROL_NONE)
					wb_buffer_printf(out, " control %s", dump_control_names[fragment->box->control]);
				dump_shift(out, fragment);
				wb_buffer_append_string(out, "\n");
				continue;
			}

			/* An inline block: its margin box's place, and its reach above the baseline (its boxes follow the lines). */
			if (fragment->box->atomic) {
				wb_buffer_printf(out, "inline-block %.2f w %.2f h %.2f", (double)layout_to_px(left + line->left + fragment->x),
				    (double)layout_to_px(fragment->width), (double)layout_to_px(fragment->ascent));
				dump_shift(out, fragment);
				wb_buffer_append_string(out, "\n");
				continue;
			}

			/* A text fragment. */
			if (box->vertical_inline) {
				wb_buffer_printf(out, "text %.2f h %.2f %upx \"", (double)layout_to_px(top + line->left + fragment->x),
				    (double)layout_to_px(fragment->width), fragment->font.pixels);
			} else {
				wb_buffer_printf(out, "text %.2f w %.2f %upx \"", (double)layout_to_px(left + line->left + fragment->x),
				    (double)layout_to_px(fragment->width), fragment->font.pixels);
			}
			wb_units_to_utf8(fragment->text, fragment->length, out);
			wb_buffer_append_string(out, "\"");
			dump_shift(out, fragment);
			wb_buffer_append_string(out, "\n");
		}
	}
}

/* Writes a fragment's shift from its line's baseline (vertical-align), when it has one. */
static void
dump_shift(
	struct wb_buffer *out,
	const struct layout_fragment *fragment)
{
	/* A fragment on the baseline writes nothing, so that the dumps of pages without vertical-align stay as they were. */
	if (fragment->shift == 0)
		return;

	/* The shift downwards, in pixels. */
	wb_buffer_printf(out, " shift %.2f", (double)layout_to_px(fragment->shift));
}

/* Writes the boxes out of the flow, the floats and the inline blocks found among a block's inline content, in tree order. */
static int
dump_out_of_flow(
	const struct layout_box *box,
	int depth,
	struct wb_buffer *out)
{
	const struct layout_box *child;
	int error;

	/* Inline boxes are searched through; a box out of the flow, a float or an inline block is written with its own content. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE || child->atomic) {
			error = dump_box(child, depth, out);
		} else {
			error = dump_out_of_flow(child, depth, out);
		}

		/* A failure stops the dump. */
		if (error != 0)
			return error;
	}

	/* Succeeded: the boxes are written. */
	return 0;
}
