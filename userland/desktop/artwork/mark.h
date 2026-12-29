/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mark as coverage masks, for the programs that draw it
 * themselves: the compositor (the greeter, the lock screen, the system bar
 * and the notices), the file manager, Settings, the installer and the image
 * viewer.  The source is compiled into each of them.
 */

#ifndef KEILAND_ARTWORK_MARK_H
#define KEILAND_ARTWORK_MARK_H

#include <stddef.h>
#include <stdint.h>

/*
 * The layers of the mark, drawn in this order, each in its own colour: the
 * bar, the bar's shade (deeper towards its foot), the leaf, the leaf's
 * shade (deeper towards its lower point), the overlap of the two panes
 * (darker, as two sheets of tinted glass are), the soft light along every
 * edge, and the sheen on the upper part of the panes.  The
 * last two are drawn in white.
 */
enum kl_mark_layer {
	KL_MARK_BAR,
	KL_MARK_BAR_SHADE,
	KL_MARK_LEAF,
	KL_MARK_LEAF_SHADE,
	KL_MARK_OVERLAP,
	KL_MARK_RIM,
	KL_MARK_SHEEN,
	KL_MARK_LAYERS
};

/*
 * The looks the mark is drawn in: on a picture or a page (the boot screen's
 * glass), and on the system bar's light glass, where it is a little deeper
 * so that it does not fade into the bar.
 */
enum kl_mark_look {
	KL_MARK_LOOK_GLASS,
	KL_MARK_LOOK_BAR,
	KL_MARK_LOOKS
};

void kl_mark_raster(unsigned layer, unsigned pixels, uint8_t *coverage, size_t stride);
void kl_mark_raster_layers(unsigned pixels, uint8_t *const coverage[KL_MARK_LAYERS], size_t stride);

/*
 * Reports the colour of a layer in a look, as 0xAARRGGBB (the alpha is the
 * layer's opacity where its coverage is full).  A look or a layer the mark
 * does not have is transparent.
 */
static inline uint32_t
kl_mark_colour(
	unsigned look,
	unsigned layer)
{
	/*
	 * The colours by look and layer: the bar pale, its shade deeper, the
	 * leaf clearer and its shade the deep blue of the boot screen, the
	 * overlap deeper still, then the white light along the edges and the
	 * sheen.  The panes are translucent, so what is behind shows through
	 * as through frosted glass.  On the bar every pane is a slightly deeper
	 * blue and nearly opaque, and the white fainter.  The table is constant
	 * for the life of the program.
	 */
	static const uint32_t table[KL_MARK_LOOKS][KL_MARK_LAYERS] = {
		{ 0xafa9c3f6U, 0x5a7fa2f0U, 0xaaa3d8faU, 0xaa3a86f5U, 0xc82f7cf3U, 0xaaffffffU, 0x3cffffffU },
		{ 0xeb7499ecU, 0x8c4a73e0U, 0xe666b0f1U, 0xe62568e3U, 0xf51b59d6U, 0x80ffffffU, 0x2effffffU }
	};

	/* Anything the table does not have draws nothing. */
	if (look >= KL_MARK_LOOKS || layer >= KL_MARK_LAYERS)
		return 0U;

	/* Reports the layer's colour in the look. */
	return table[look][layer];
}

#endif
