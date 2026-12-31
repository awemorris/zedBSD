/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The key of a group's picture: a 64-bit hash of what the group draws,
 * which tells the GPU renderer that the picture it kept (layer.h) is still
 * the picture the group would give.  It depends on the display list only
 * (no Vulkan), so a host test builds it alone.
 *
 * Everything the picture's pixels depend on goes into the key: the kind and
 * the place of each item inside the picture (relative to the picture's whole
 * pixel origin, with its fraction, so that a move by a fraction of a pixel
 * changes the key and a move by whole pixels does not change what is drawn),
 * the colors, the fonts and glyphs, the images and the videos' pictures, the
 * clips and the nested groups' filters and maps, the group's own filters,
 * and the picture's scale and size.  The group's own place and map stay out:
 * a group that only moves or turns keeps its picture.
 */

#ifndef KEILAND_BROWSER_PAINT_LAYER_KEY_H
#define KEILAND_BROWSER_PAINT_LAYER_KEY_H

#include "paint/paint.h"

/*
 * What a key is made against: where the picture is and how it is drawn.
 * origin_x and origin_y are the whole pixel in the parent's pixels the
 * picture's top left is at; width and height its size in texels and scale
 * the texels to a pixel of the group; scroll_y the scroll every item of the
 * group is drawn at (a group that is drawn apart draws all its items by the
 * group's scroll).  video_serial (or NULL) gives the serial of the picture
 * the CPU holds for a video item that is not a hole (0 when it holds none),
 * which changes from frame to frame.  turned is nonzero for a group the page
 * turns, whose color functions at the end of its filters are drawn into its
 * picture (otherwise they are applied as the picture is composed, and the key
 * leaves them out).  baked_fade is nonzero when the opacity of a group's
 * pixels is drawn into the picture (the CPU's) rather than put on as it is
 * composed, so that the key holds it.  budget (or NULL) says which url()
 * programs the frame left out.
 */
struct layer_key_input {
	int origin_x;
	int origin_y;
	uint32_t width;
	uint32_t height;
	float scale;
	layout_unit scroll_y;
	uint64_t (*video_serial)(void *context, const struct paint_item *video);
	void *context;
	int turned;
	int baked_fade;
	const struct paint_budget *budget;
};

/* Tells whether an item draws only above or below a picture tall pixels high whose top is top (layer-key.c). */
int layer_item_away(const struct paint_item *item, layout_unit top, float tall);

/* The key of the group in list that starts at start and ends at end (layer-key.c). */
uint64_t layer_key(const struct paint_list *list, size_t start, size_t end, const struct layer_key_input *input, int *text);

/* The key of a backdrop's filtered picture, and more bytes mixed into a hash (layer-key.c). */
uint64_t layer_key_backdrop(const struct css_filter *filters, int count, const int grab[4], uint32_t canvas, uint64_t generation);
uint64_t layer_key_mix(uint64_t hash, const void *data, size_t size);
uint64_t layer_key_mix_words(uint64_t hash, const void *data, size_t size);

#endif
