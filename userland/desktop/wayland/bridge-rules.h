/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rules of the bridge, which draws with one GPU and shows the
 * picture on the display of another: how a device is picked by name, which
 * display mode shows the picture, where the picture sits in it, how the
 * pixels are copied and how the cursor is laid over them, and how three
 * frame buffers are handed from the drawing side to the showing side.
 * Nothing here touches Vulkan, so a host test can run every rule.
 */

#ifndef KWL_BRIDGE_RULES_H
#define KWL_BRIDGE_RULES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The longest device name text (with its end) the bridge keeps. */
#define KWL_BRIDGE_NAME_MAX	64U

/* The largest cursor image the bridge lays over a frame, in pixels on a side; it is the display's own hardware cursor limit. */
#define KWL_BRIDGE_CURSOR_MAX	64U

/* The picture has the size of a mode of the display, and is copied as it is. */
#define KWL_BRIDGE_PATH_EXACT	1U

/* The picture is blitted at a whole-number scale (1 or more) into the display's current mode, with black around it. */
#define KWL_BRIDGE_PATH_SCALED	2U

/* The device cannot blit: the picture is copied unscaled to the middle of the current mode, with black around it. */
#define KWL_BRIDGE_PATH_CENTER	3U

/* One mode of a display: its size in pixels and its refresh in millihertz. */
struct kwl_bridge_mode {
	uint32_t width;
	uint32_t height;
	uint32_t refresh_mhz;
};

/* A rectangle in pixels; x and y are the top left corner and may be outside the area it is laid in only for a cursor. */
struct kwl_bridge_rect {
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
};

/*
 * Tells whether a device name contains a wanted text, ignoring the case of
 * ASCII letters.
 *
 * device_name may be NULL (no match).  wanted may be NULL or empty (no
 * match: an empty wish names no device).  Returns 1 for a match, else 0.
 */
int kwl_bridge_name_matches(const char *device_name, const char *wanted);

/*
 * Tells whether the options ask for the bridge's form: a scanout text that
 * names a device other than the one the render text names.  The same text
 * for both names one device, which draws and shows without a bridge, so it
 * is no bridge's form.
 *
 * render_text and scanout_text may be NULL or empty (no text given).
 * Returns 1 for the bridge's form, else 0.
 */
int kwl_bridge_form_wanted(const char *render_text, const char *scanout_text);

/*
 * Tells whether the programs the compositor starts are told the device the
 * compositor draws on (so that their Vulkan instance lists that device
 * first): when the bridge draws on one device and shows on another, or
 * when the machine has two or more physical devices (a Vulkan client that
 * took another device could not hand its buffers to the compositor).  A
 * machine with one device and no bridge tells nothing.
 *
 * bridge: non-zero for the bridge's form.  physical_count: how many
 * physical devices the compositor's instance lists (0 when it could not
 * tell).  Returns 1 to tell, else 0.
 */
int kwl_client_device_wanted(unsigned bridge, unsigned physical_count);

/*
 * Picks the display mode that shows a picture of want_w x want_h.
 *
 * With exact set and a mode of exactly that size in modes, the one whose
 * refresh is nearest to 60000 mHz is picked (the earlier one when two are
 * as near) and *path is KWL_BRIDGE_PATH_EXACT.  Otherwise the mode of the
 * native size (native_w x native_h) nearest to 60000 mHz is picked; with no
 * such mode, the mode of the largest area (the earlier one on a tie).  The
 * path is then KWL_BRIDGE_PATH_SCALED when can_blit is set, and
 * KWL_BRIDGE_PATH_CENTER otherwise.
 *
 * modes: count entries, not NULL.  want_w and want_h: not 0.
 * Returns 0 with *index (into modes) and *path set, or an errno value with
 * both untouched:
 *   EINVAL   count is 0, modes is NULL, or want_w or want_h is 0.
 *   ENOTSUP  the picked mode cannot hold the picture (it is smaller than
 *            want_w x want_h in either direction).
 */
int kwl_bridge_mode_pick(const struct kwl_bridge_mode *modes, unsigned count, uint32_t want_w, uint32_t want_h,
    uint32_t native_w, uint32_t native_h, int exact, int can_blit, unsigned *index, unsigned *path);

/*
 * Places a src_w x src_h picture in the middle of a dst_w x dst_h area.
 *
 * With integer_scale set the picture is enlarged by the largest whole
 * number K (1 or more) that still fits; otherwise K is 1.  *scale gets K
 * and *rect the placed picture (its size is K times the source's).  Products
 * are computed in 64 bits.
 *
 * Returns 0, or EINVAL when a size is 0 or the source is larger than the
 * area in either direction (both outputs untouched).
 */
int kwl_bridge_fit(uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h, int integer_scale,
    struct kwl_bridge_rect *rect, uint32_t *scale);

/*
 * Copies 4-byte pixels, rows packed with no gap.
 *
 * With swizzle set, byte 0 and byte 2 of every pixel are exchanged
 * (BGRA to RGBA or back).  A width or height of 0 does nothing.  dst and
 * src must not overlap, and each must hold width * height * 4 bytes.
 */
void kwl_bridge_copy_pixels(uint8_t *dst, const uint8_t *src, uint32_t width, uint32_t height, int swizzle);

/*
 * Lays a cursor over a frame (the "over" operation).
 *
 * The cursor is premultiplied-alpha 0xAARRGGBB; the frame is BGRA in
 * memory, or RGBA when swizzle is set.  Each colour byte becomes
 * s + (d * (255 - a) + 127) / 255 for the cursor's byte s with alpha a and
 * the frame's byte d; the frame's alpha byte is treated the same way.  What
 * falls outside the frame is cut off.  x and y (the cursor's top left) may
 * be negative.  A cursor with cw or ch of 0, or over KWL_BRIDGE_CURSOR_MAX
 * on a side, changes nothing.
 */
void kwl_bridge_blend_cursor(uint8_t *frame, uint32_t fw, uint32_t fh, int swizzle,
    const uint32_t *cursor, uint32_t cw, uint32_t ch, int32_t x, int32_t y);

/*
 * Three buffers handed from the drawing side to the showing side: the
 * drawing side writes into back, the showing side reads front, and
 * pending is the newest finished picture waiting between them.  The three
 * indexes are always three different values of 0, 1 and 2.  The caller
 * holds a lock around every call.
 */
struct kwl_bridge_triple {
	unsigned back;
	unsigned pending;
	unsigned front;
	/* How many pictures were published, and the count of the one now in front. */
	uint64_t pending_seq;
	uint64_t front_seq;
};

/* Sets back 0, pending 1, front 2 and both counts to 0. */
void kwl_bridge_triple_init(struct kwl_bridge_triple *triple);

/* The drawing side finished back: swaps back and pending and counts one more picture. */
void kwl_bridge_triple_publish(struct kwl_bridge_triple *triple);

/*
 * The showing side asks for the newest picture.  When pending_seq differs
 * from front_seq, swaps front and pending, sets front_seq to pending_seq
 * and returns 1; otherwise changes nothing and returns 0.
 */
int kwl_bridge_triple_take(struct kwl_bridge_triple *triple);

#ifdef __cplusplus
}
#endif

#endif
