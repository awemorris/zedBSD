/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Two small rules of the titlebar presentation (titlebar-shell.c), apart
 * from the server so that the host tests run them alone: the colour a
 * control's ground is built from, and what becomes of a keyboard request
 * a client made for a text control (focus_control).
 */

#ifndef KWL_TITLEBAR_POLICY_H
#define KWL_TITLEBAR_POLICY_H

#include "../artwork/theme-colors.h"

/*
 * The colour of a control's ground (the box of a breadcrumb, a field, a
 * lit button, a segmented group's pill) at the given opacity.  It is white in
 * the light appearance.  In the dark one it is the system bar's own black,
 * without the scene that shows through the bar and the window: a little
 * darker than the titlebar under it, never a plain black.
 *
 * The glass's drawing turns the lightness of a colour over in the dark
 * appearance, so the ground is the colour it turns into that black.  It does
 * not for a window docked in the system bar, which draws with its colours
 * kept (the bar is dark already): there the ground is the black itself.
 */
static inline void
kwl_titlebar_ground(
	int dark,
	unsigned keep_colours,
	float alpha,
	float *ground)
{
	float turned;

	/* White, in the light appearance. */
	ground[3] = alpha;
	if (dark == 0) {
		ground[0] = 1.0f;
		ground[1] = 1.0f;
		ground[2] = 1.0f;
		return;
	}

	/* What turning over takes away again: one less the greatest and the least channel (the blue and the red). */
	turned = 0.0f;
	if (keep_colours == 0U)
		turned = 1.0f - (KA_BAR_RED + KA_BAR_BLUE);

	/* The bar's black, or the colour that is turned into it. */
	ground[0] = KA_BAR_RED + turned;
	ground[1] = KA_BAR_GREEN + turned;
	ground[2] = KA_BAR_BLUE + turned;
}

/* What to do with a keyboard request that waits for its window's next frame. */
enum kwl_titlebar_focus_verdict {
	KWL_TITLEBAR_FOCUS_RUN,
	KWL_TITLEBAR_FOCUS_KEEP,
	KWL_TITLEBAR_FOCUS_DROP
};

/*
 * A request is carried out only while its window has the keyboard.  A
 * window that had it once and has not now is one the user left: the request
 * was made for a window that is not in front, so it is dropped.  A window
 * that has not had the keyboard yet is a new one that is still to receive it,
 * so the request waits.
 */
static inline enum kwl_titlebar_focus_verdict
kwl_titlebar_focus_verdict(
	int has_keyboard,
	unsigned had_keyboard)
{
	if (has_keyboard != 0)
		return KWL_TITLEBAR_FOCUS_RUN;
	if (had_keyboard != 0U)
		return KWL_TITLEBAR_FOCUS_DROP;
	return KWL_TITLEBAR_FOCUS_KEEP;
}

#endif
