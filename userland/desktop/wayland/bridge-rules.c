/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure rules of the bridge (see bridge-rules.h).
 */

#include "bridge-rules.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* The refresh the bridge prefers, in millihertz. */
#define BRIDGE_PREFERRED_MHZ	60000U

static unsigned char bridge_lower(unsigned char letter);
static uint32_t bridge_distance(uint32_t refresh_mhz);
static unsigned bridge_nearest(const struct kwl_bridge_mode *modes, unsigned count, uint32_t width, uint32_t height, int *found);
static unsigned bridge_largest(const struct kwl_bridge_mode *modes, unsigned count);
static uint8_t bridge_over(uint8_t source, uint8_t destination, uint8_t alpha);

/*
 * Tells whether the options ask for the bridge's form (see bridge-rules.h).
 */
int
kwl_bridge_form_wanted(
	const char *render_text,
	const char *scanout_text)
{
	/* Without a scanout text nothing shows on another device. */
	if (scanout_text == NULL || scanout_text[0] == '\0')
		return 0;

	/* A render text that is the scanout text names the one device that does both. */
	if (render_text != NULL && strcmp(render_text, scanout_text) == 0)
		return 0;

	/* Succeeded: the two devices differ or the render device is left to be found. */
	return 1;
}

/*
 * Tells whether a device name contains a wanted text, ignoring the case of
 * ASCII letters.
 */
int
kwl_bridge_name_matches(
	const char *device_name,
	const char *wanted)
{
	size_t name_length;
	size_t wanted_length;
	size_t start;
	size_t at;
	unsigned char name_letter;
	unsigned char wanted_letter;
	int same;

	/* An absent name or an empty wish names no device. */
	if (device_name == NULL)
		return 0;
	if (wanted == NULL)
		return 0;
	if (wanted[0] == '\0')
		return 0;

	/* A wish longer than the name cannot be inside it. */
	name_length = strlen(device_name);
	wanted_length = strlen(wanted);
	if (wanted_length > name_length)
		return 0;

	/* Tries every position of the name as the start of the wish. */
	for (start = 0U;
	     start + wanted_length <= name_length;
	     start++) {
		same = 1;
		for (at = 0U;
		     at < wanted_length;
		     at++) {
			name_letter = bridge_lower((unsigned char)device_name[start + at]);
			wanted_letter = bridge_lower((unsigned char)wanted[at]);
			if (name_letter != wanted_letter) {
				same = 0;
				break;
			}
		}
		if (same)
			return 1;
	}

	/* No position matched. */
	return 0;
}

/*
 * Tells whether the programs the compositor starts are told the device it
 * draws on.
 */
int
kwl_client_device_wanted(
	unsigned bridge,
	unsigned physical_count)
{
	/* The bridge's form always names the device it draws on. */
	if (bridge != 0U)
		return 1;

	/* With two or more devices a client could take one the compositor does not draw on. */
	if (physical_count >= 2U)
		return 1;

	/* One device (or none known): nothing to choose between. */
	return 0;
}

/*
 * Picks the display mode that shows a picture of the wanted size.
 */
int
kwl_bridge_mode_pick(
	const struct kwl_bridge_mode *modes,
	unsigned count,
	uint32_t want_w,
	uint32_t want_h,
	uint32_t native_w,
	uint32_t native_h,
	int exact,
	int can_blit,
	unsigned *index,
	unsigned *path)
{
	unsigned picked;
	unsigned picked_path;
	int found;

	/* A list that is absent or empty, and a picture without a size, cannot be shown. */
	if (modes == NULL)
		return EINVAL;
	if (count == 0U)
		return EINVAL;
	if (want_w == 0U)
		return EINVAL;
	if (want_h == 0U)
		return EINVAL;

	/* A mode of exactly the picture's size is taken as it is when it was asked for. */
	found = 0;
	picked = 0U;
	picked_path = KWL_BRIDGE_PATH_EXACT;
	if (exact != 0)
		picked = bridge_nearest(modes, count, want_w, want_h, &found);

	/* Otherwise the display's own size, or the largest mode when it has no mode of its own size. */
	if (!found) {
		picked = bridge_nearest(modes, count, native_w, native_h, &found);
		if (!found)
			picked = bridge_largest(modes, count);

		/* The picture is enlarged into that mode when the device can blit, else centred. */
		picked_path = KWL_BRIDGE_PATH_CENTER;
		if (can_blit != 0)
			picked_path = KWL_BRIDGE_PATH_SCALED;
	}

	/* A mode smaller than the picture cannot hold it. */
	if (modes[picked].width < want_w)
		return ENOTSUP;
	if (modes[picked].height < want_h)
		return ENOTSUP;

	/* Publishes the choice only now that it holds. */
	*index = picked;
	*path = picked_path;
	return 0;
}

/*
 * Places a picture in the middle of an area at the largest whole scale.
 */
int
kwl_bridge_fit(
	uint32_t src_w,
	uint32_t src_h,
	uint32_t dst_w,
	uint32_t dst_h,
	int integer_scale,
	struct kwl_bridge_rect *rect,
	uint32_t *scale)
{
	uint64_t across;
	uint64_t down;
	uint64_t factor;
	uint64_t placed_w;
	uint64_t placed_h;

	/* Sizes of 0 and a picture larger than its area cannot be placed. */
	if (src_w == 0U || src_h == 0U)
		return EINVAL;
	if (dst_w == 0U || dst_h == 0U)
		return EINVAL;
	if (src_w > dst_w)
		return EINVAL;
	if (src_h > dst_h)
		return EINVAL;

	/* How many times the picture fits across and down, whole times only. */
	factor = 1U;
	if (integer_scale != 0) {
		across = (uint64_t)dst_w / (uint64_t)src_w;
		down = (uint64_t)dst_h / (uint64_t)src_h;
		factor = across;
		if (down < factor)
			factor = down;
	}

	/* The placed size, in 64 bits so that a large factor cannot wrap. */
	placed_w = (uint64_t)src_w * factor;
	placed_h = (uint64_t)src_h * factor;

	/* The picture in the middle of the area. */
	rect->x = (int32_t)(((uint64_t)dst_w - placed_w) / 2U);
	rect->y = (int32_t)(((uint64_t)dst_h - placed_h) / 2U);
	rect->width = (uint32_t)placed_w;
	rect->height = (uint32_t)placed_h;
	*scale = (uint32_t)factor;
	return 0;
}

/*
 * Copies 4-byte pixels, optionally exchanging bytes 0 and 2.
 */
void
kwl_bridge_copy_pixels(
	uint8_t *dst,
	const uint8_t *src,
	uint32_t width,
	uint32_t height,
	int swizzle)
{
	size_t count;
	size_t at;
	uint8_t first;
	uint8_t third;

	/* An empty picture has nothing to copy. */
	if (width == 0U || height == 0U)
		return;
	count = (size_t)width * (size_t)height;

	/* A plain copy is one move. */
	if (swizzle == 0) {
		memcpy(dst, src, count * 4U);
		return;
	}

	/* Each pixel with its first and third bytes exchanged. */
	for (at = 0U;
	     at < count;
	     at++) {
		first = src[at * 4U];
		third = src[at * 4U + 2U];
		dst[at * 4U] = third;
		dst[at * 4U + 1U] = src[at * 4U + 1U];
		dst[at * 4U + 2U] = first;
		dst[at * 4U + 3U] = src[at * 4U + 3U];
	}
}

/*
 * Lays a premultiplied-alpha cursor over a frame.
 */
void
kwl_bridge_blend_cursor(
	uint8_t *frame,
	uint32_t fw,
	uint32_t fh,
	int swizzle,
	const uint32_t *cursor,
	uint32_t cw,
	uint32_t ch,
	int32_t x,
	int32_t y)
{
	uint32_t row;
	uint32_t column;
	int64_t frame_x;
	int64_t frame_y;
	uint32_t word;
	uint8_t alpha;
	uint8_t red;
	uint8_t green;
	uint8_t blue;
	uint8_t *pixel;
	size_t blue_at;
	size_t red_at;

	/* A cursor that is empty or larger than the display's own limit is not drawn. */
	if (cw == 0U || ch == 0U)
		return;
	if (cw > KWL_BRIDGE_CURSOR_MAX || ch > KWL_BRIDGE_CURSOR_MAX)
		return;

	/* Where the blue and red bytes are in the frame's pixel. */
	blue_at = 0U;
	red_at = 2U;
	if (swizzle != 0) {
		blue_at = 2U;
		red_at = 0U;
	}

	/* Every cursor pixel that lands inside the frame is laid over its frame pixel. */
	for (row = 0U;
	     row < ch;
	     row++) {
		frame_y = (int64_t)y + (int64_t)row;
		if (frame_y < 0 || frame_y >= (int64_t)fh)
			continue;
		for (column = 0U;
		     column < cw;
		     column++) {
			frame_x = (int64_t)x + (int64_t)column;
			if (frame_x < 0 || frame_x >= (int64_t)fw)
				continue;

			/* The cursor pixel's four bytes. */
			word = cursor[(size_t)row * (size_t)cw + (size_t)column];
			alpha = (uint8_t)(word >> 24);
			red = (uint8_t)(word >> 16);
			green = (uint8_t)(word >> 8);
			blue = (uint8_t)word;

			/* The frame pixel under it. */
			pixel = frame + ((size_t)frame_y * (size_t)fw + (size_t)frame_x) * 4U;
			pixel[blue_at] = bridge_over(blue, pixel[blue_at], alpha);
			pixel[1] = bridge_over(green, pixel[1], alpha);
			pixel[red_at] = bridge_over(red, pixel[red_at], alpha);
			pixel[3] = bridge_over(alpha, pixel[3], alpha);
		}
	}
}

/*
 * Sets the three buffers to their first roles.
 */
void
kwl_bridge_triple_init(
	struct kwl_bridge_triple *triple)
{
	/* Back 0, pending 1, front 2, and nothing published. */
	triple->back = 0U;
	triple->pending = 1U;
	triple->front = 2U;
	triple->pending_seq = 0U;
	triple->front_seq = 0U;
}

/*
 * Makes the buffer just drawn the newest picture waiting.
 */
void
kwl_bridge_triple_publish(
	struct kwl_bridge_triple *triple)
{
	unsigned drawn;

	/* The drawn buffer waits as pending, and the one it replaces is drawn into next. */
	drawn = triple->back;
	triple->back = triple->pending;
	triple->pending = drawn;
	triple->pending_seq++;
}

/*
 * Takes the newest picture waiting, when there is one.
 */
int
kwl_bridge_triple_take(
	struct kwl_bridge_triple *triple)
{
	unsigned newest;

	/* Nothing new since the picture now in front. */
	if (triple->pending_seq == triple->front_seq)
		return 0;

	/* The waiting picture comes to the front. */
	newest = triple->pending;
	triple->pending = triple->front;
	triple->front = newest;
	triple->front_seq = triple->pending_seq;
	return 1;
}

/* Returns the lower case of an ASCII letter and every other byte as it is. */
static unsigned char
bridge_lower(
	unsigned char letter)
{
	if (letter >= 'A' && letter <= 'Z')
		return (unsigned char)(letter - 'A' + 'a');
	return letter;
}

/* Returns how far a refresh is from the preferred one, in millihertz. */
static uint32_t
bridge_distance(
	uint32_t refresh_mhz)
{
	if (refresh_mhz >= BRIDGE_PREFERRED_MHZ)
		return refresh_mhz - BRIDGE_PREFERRED_MHZ;
	return BRIDGE_PREFERRED_MHZ - refresh_mhz;
}

/*
 * Returns the index of the mode of a size whose refresh is nearest to the
 * preferred one (the earlier one on a tie), and sets *found to 1; sets
 * *found to 0 when no mode has the size.
 */
static unsigned
bridge_nearest(
	const struct kwl_bridge_mode *modes,
	unsigned count,
	uint32_t width,
	uint32_t height,
	int *found)
{
	unsigned index;
	unsigned best;
	uint32_t best_distance;
	uint32_t distance;

	/* Looks at every mode of the size and keeps the nearest. */
	*found = 0;
	best = 0U;
	best_distance = 0U;
	for (index = 0U;
	     index < count;
	     index++) {
		if (modes[index].width != width)
			continue;
		if (modes[index].height != height)
			continue;
		distance = bridge_distance(modes[index].refresh_mhz);
		if (!*found || distance < best_distance) {
			best = index;
			best_distance = distance;
			*found = 1;
		}
	}
	return best;
}

/* Returns the index of the mode of the largest area (the earlier one on a tie). */
static unsigned
bridge_largest(
	const struct kwl_bridge_mode *modes,
	unsigned count)
{
	unsigned index;
	unsigned best;
	uint64_t area;
	uint64_t best_area;

	/* Compares the areas in 64 bits. */
	best = 0U;
	best_area = (uint64_t)modes[0].width * (uint64_t)modes[0].height;
	for (index = 1U;
	     index < count;
	     index++) {
		area = (uint64_t)modes[index].width * (uint64_t)modes[index].height;
		if (area > best_area) {
			best = index;
			best_area = area;
		}
	}
	return best;
}

/* Returns source + (destination * (255 - alpha) + 127) / 255, held at 255. */
static uint8_t
bridge_over(
	uint8_t source,
	uint8_t destination,
	uint8_t alpha)
{
	uint32_t sum;

	sum = (uint32_t)source + ((uint32_t)destination * (255U - (uint32_t)alpha) + 127U) / 255U;
	if (sum > 255U)
		sum = 255U;
	return (uint8_t)sum;
}
