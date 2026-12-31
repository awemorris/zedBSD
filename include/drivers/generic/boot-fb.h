/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The framebuffer the firmware or the boot loader left on the screen, as a
 * board without its own display driver uses it: the text console's
 * surface (drivers/generic/fb-text.h) and the /dev/graphics backend at the
 * firmware's priority.
 */

#ifndef KERN_DRIVERS_GENERIC_BOOT_FB_H
#define KERN_DRIVERS_GENERIC_BOOT_FB_H

#include <stdint.h>

struct drv_text_layout;
struct kern_boot_framebuffer;
struct kern_text_range;

/*
 * Maps the screen a board read with kern_boot_framebuffer(), its format
 * one of KERN_BOOT_FRAMEBUFFER_RGBX8888, KERN_BOOT_FRAMEBUFFER_BGRX8888
 * and KERN_BOOT_FRAMEBUFFER_XRGB8888 and its pitch in bytes.  opaque
 * holds the bits every pixel carries set, as the 32-bit word the
 * processor stores (the alpha byte of a plane that blends by it; 0 when
 * the byte is not looked at).
 *
 * Returns 0, ENODEV for a form the driver cannot draw, or the error of the
 * mapping.  A second call, by either form of the start, does nothing.
 */
int
drv_boot_fb_init(
	const struct kern_boot_framebuffer *screen,
	uint32_t opaque);

/*
 * Maps a screen whose every pixel is one byte, an index into the
 * display's colour table, which the firmware loaded and the driver never
 * changes; the screen's format is not looked at and its pitch is in
 * bytes.  palette lists, as 0xRRGGBB, the colour each of the table's
 * first entries (at most 256) shows; every colour is drawn with the
 * listed entry nearest to it, and /dev/graphics reports the mode as 8 bits
 * a pixel.  The list is read during the call only.
 *
 * Returns 0, ENODEV for a form the driver cannot draw or a missing list,
 * or the error of the mapping.  A second call, by either form of the
 * start, does nothing.
 */
int
drv_boot_fb_init_indexed(
	const struct kern_boot_framebuffer *screen,
	const uint32_t *palette,
	unsigned entries);

/*
 * Tells whether the framebuffer is mapped and can be drawn.
 */
int
drv_boot_fb_ready(
	void);

/*
 * Reports the size of the framebuffer in pixels; zero before it is mapped.
 */
void
drv_boot_fb_get_size(
	unsigned *width,
	unsigned *height);

/*
 * Fills a rectangle with one 0xRRGGBB color, clipped to the screen.
 */
void
drv_boot_fb_fill(
	unsigned x,
	unsigned y,
	unsigned width,
	unsigned height,
	uint32_t color);

/*
 * Draws one character of the layout's font (drivers/generic/text-draw.h) in
 * a cell whose top-left pixel is x, y: the set points in foreground and the
 * others in background, both 0xRRGGBB.
 */
void
drv_boot_fb_glyph(
	const struct drv_text_layout *layout,
	unsigned x,
	unsigned y,
	unsigned character,
	uint32_t foreground,
	uint32_t background);

/*
 * Offers the framebuffer to /dev/graphics at the firmware's priority.
 *
 * Returns 0, ENODEV when the framebuffer is not mapped or the kernel has
 * no /dev/graphics, or the error of the registration.
 */
int
drv_boot_fb_register_backend(
	void);

/*
 * Gives the framebuffer up until the display core restarts the console on
 * it.
 *
 * Nothing is drawn on it, and the driver's mapping of it and the early
 * console's, which the kernel hands over as a mapping of exactly the
 * screen once the console prints through the kernel, are removed (the
 * hardware is not written).  Returns 0 when no mapping of the screen is
 * left or the screen lies outside the count ranges, the error of a failed
 * removal, or EBUSY for a mapping kept for good, when the screen lies in
 * them.  A later call waits for the first one and judges against its own
 * ranges; one that follows a restart removes only the driver's mapping,
 * because the early console's is gone already.
 * The caller stopped the console's drawing first, and holds /dev/graphics's
 * lock when /dev/graphics draws here; thread context, it may sleep.  It is
 * also /dev/graphics's backend end, which a restart does not undo:
 * /dev/graphics does not come back.
 */
int
drv_boot_fb_end(
	const struct kern_text_range *ranges,
	unsigned count);

/*
 * Maps the screen again after an end, for the text console to draw on.
 *
 * The screen must be the one that was mapped (physical base, width, height,
 * pitch and format; the size aside).  Returns 0 with the framebuffer
 * drawable again, also when it was never ended; ENOTSUP, changing nothing,
 * when nothing was ever mapped; EINVAL for no screen; ESTALE, changing
 * nothing, for another screen; or the error of the mapping, which leaves
 * the framebuffer ended.  Thread context; it may sleep.
 */
int
drv_boot_fb_restart(
	const struct kern_boot_framebuffer *surface);

#endif
