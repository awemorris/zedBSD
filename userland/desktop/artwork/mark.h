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
 * The layers of the mark, a Baikamo flower of frosted glass, drawn in this
 * order, each in its own colour: the five petals, their shade (sky blue
 * towards the heart of the flower and along their outline), the yellow
 * heart, its shade (warmer towards its edge), the pale blue veins in the
 * gaps between the petals, the soft light just inside every petal's edge,
 * and the sheen over the upper part of the flower.  The veins are left
 * out of a small mark, where they would only blur it.
 */
enum kl_mark_layer {
	KL_MARK_PETAL,
	KL_MARK_PETAL_SHADE,
	KL_MARK_HEART,
	KL_MARK_HEART_SHADE,
	KL_MARK_VEIN,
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
	 * The colours by look and layer: the petals white with a breath of
	 * blue, their shade the sky of the boot screen, the heart a soft warm
	 * yellow with a deeper rim, the veins pale blue, then the white light
	 * along the edges and the sheen.  The petals are translucent, so what
	 * is behind shows through as through frosted glass.  On the bar every
	 * layer is a little deeper and more opaque.  The table is constant for
	 * the life of the program.
	 */
	static const uint32_t table[KL_MARK_LOOKS][KL_MARK_LAYERS] = {
		{ 0xe0f4f9ffU, 0xb07fb2ecU, 0xf2ffe9a6U, 0xd8f2b23cU, 0xe68fbdeeU, 0xc8ffffffU, 0x50ffffffU },
		{ 0xf0e6effcU, 0xc4608fe0U, 0xfaffe08aU, 0xe8eba42aU, 0xf0699fe4U, 0x9cffffffU, 0x38ffffffU }
	};

	/* Anything the table does not have draws nothing. */
	if (look >= KL_MARK_LOOKS || layer >= KL_MARK_LAYERS)
		return 0U;

	/* Reports the layer's colour in the look. */
	return table[look][layer];
}

#endif
