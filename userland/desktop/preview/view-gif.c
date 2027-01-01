/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The view (view.h) of a GIF.  A GIF of one frame is a still picture with its
 * levels.  An animated one is every frame, composed on its screen as the
 * frames' disposal and transparency say, after a table of their delays.  The
 * frames are composed and written one at a time, so only the screen, the copy
 * kept for a frame that is undone and the halved frame are held.  A GIF whose
 * frames are more than a view holds (in number or in bytes), or one too large
 * to be read whole in the program's memory, is a still picture of its first
 * frame.  The pixels and the delays are the ones Image Viewer makes of the
 * same file.
 */

#include "gif.h"
#include "view-make.h"

#include "userland/desktop/picture/picture.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most pixels of a GIF's screen: a still picture is composed whole and then halved. */
#define VIEW_GIF_SCREEN_PIXELS	(128UL * 1024UL * 1024UL)

/* What a delay shorter than PREVIEW_VIEW_DELAY_MIN is taken for, in milliseconds (as browsers do). */
#define VIEW_GIF_DELAY_DEFAULT	100U

/* The bytes of a pixel, and of a frame's delay in the file. */
#define VIEW_GIF_PIXEL_BYTES	4U
#define VIEW_GIF_DELAY_BYTES	4U

static int view_gif_whole(GifFileType *gif, const struct preview_request *request, int output);
static int view_gif_cut_off(GifFileType *gif, const struct preview_request *request, int output);
static int view_gif_screen(const GifFileType *gif);
static int view_gif_animated(const GifFileType *gif);
static int view_gif_still(GifFileType *gif, const struct preview_request *request, int output);
static int view_gif_animation(GifFileType *gif, const struct preview_request *request, int output);
static int view_gif_head(GifFileType *gif, const struct preview_view_head *head, int output);
static int view_gif_frames(GifFileType *gif, int rounds, int output);
static int view_gif_frame(uint32_t *screen, int width, int height, int rounds, int output);
static void view_gif_control(GifFileType *gif, int index, GraphicsControlBlock *control);
static void view_gif_clear(const GifFileType *gif, int index, uint32_t *screen);

/*
 * Writes the view of a GIF to a descriptor, its longest side at most the one
 * asked.  Returns the exit status (PREVIEW_*).
 */
int
preview_view_gif(
	const unsigned char *data,
	size_t size,
	const struct preview_request *request,
	int output)
{
	GifFileType *gif;
	int result;
	int status;
	int error;

	/* Reads every record of the GIF from its bytes. */
	gif = NULL;
	error = preview_gif_open(data, size, &gif);

	/* Writes the whole GIF's view, or what was read before memory ran out. */
	if (error == 0)
		result = view_gif_whole(gif, request, output);
	else if (error == ENOMEM)
		result = view_gif_cut_off(gif, request, output);
	else
		result = PREVIEW_DAMAGED;

	/* Frees the records, where there are any. */
	if (gif != NULL)
		(void)DGifCloseFile(gif, &status);

	/* A view that could not be made. */
	if (result != PREVIEW_OK)
		return result;

	/* Succeeded: the view is written. */
	return PREVIEW_OK;
}

/* Writes the view of a GIF read whole: every frame of an animated one, else the first as a still picture; PREVIEW_OK or the exit status. */
static int
view_gif_whole(
	GifFileType *gif,
	const struct preview_request *request,
	int output)
{
	int animated;
	int result;

	/* A GIF without a frame shows nothing. */
	if (gif->ImageCount < 1)
		return PREVIEW_DAMAGED;

	/* Refuses a screen of a size that is not decoded. */
	result = view_gif_screen(gif);
	if (result != PREVIEW_OK)
		return result;

	/* Writes the frames, or the one shown when there is no animation to keep. */
	animated = view_gif_animated(gif);
	if (animated)
		result = view_gif_animation(gif, request, output);
	else
		result = view_gif_still(gif, request, output);
	if (result != PREVIEW_OK)
		return result;

	/* Succeeded: the view is written. */
	return PREVIEW_OK;
}

/* Writes the still view of the first frame of a GIF whose reading ran out of memory; PREVIEW_OK, or the exit status. */
static int
view_gif_cut_off(
	GifFileType *gif,
	const struct preview_request *request,
	int output)
{
	const SavedImage *first;
	int index;
	int result;

	/* Nothing read has no frame to show. */
	if (gif == NULL || gif->ImageCount < 1)
		return PREVIEW_NO_MEMORY;

	/* A first frame without its pixels was not read. */
	first = &gif->SavedImages[0];
	if (first->RasterBits == NULL)
		return PREVIEW_NO_MEMORY;

	/* The last frame counted may be cut off: an interlaced one's rows may not have been put in place. */
	if (gif->ImageCount == 1 && first->ImageDesc.Interlace)
		return PREVIEW_NO_MEMORY;

	/* Refuses a screen of a size that is not decoded. */
	result = view_gif_screen(gif);
	if (result != PREVIEW_OK)
		return result;

	/* Frees the pixels of the frames not shown, whose memory the screen needs. */
	for (index = 1; index < gif->ImageCount; index++) {
		free(gif->SavedImages[index].RasterBits);
		gif->SavedImages[index].RasterBits = NULL;
	}

	/* Writes the first frame. */
	result = view_gif_still(gif, request, output);
	if (result != PREVIEW_OK)
		return result;

	/* Succeeded: the first frame is written. */
	return PREVIEW_OK;
}

/* Tells whether a GIF's screen is of a size that is decoded: PREVIEW_OK, or PREVIEW_TOO_LARGE. */
static int
view_gif_screen(
	const GifFileType *gif)
{
	size_t pixels;

	/* A screen with no width or height cannot be shown. */
	if (gif->SWidth <= 0 || gif->SHeight <= 0)
		return PREVIEW_TOO_LARGE;

	/* Either side over the largest of a view. */
	if (gif->SWidth > PREVIEW_VIEW_SIDE_MAX || gif->SHeight > PREVIEW_VIEW_SIDE_MAX)
		return PREVIEW_TOO_LARGE;

	/* More pixels than the program composes (the sides are bounded, so the product fits). */
	pixels = (size_t)gif->SWidth * (size_t)gif->SHeight;
	if (pixels > VIEW_GIF_SCREEN_PIXELS)
		return PREVIEW_TOO_LARGE;

	/* Succeeded: a screen that is decoded. */
	return PREVIEW_OK;
}

/* Tells whether a GIF of an accepted screen is kept as frames: 1, or 0 for one frame or more than a view holds. */
static int
view_gif_animated(
	const GifFileType *gif)
{
	size_t pixels;
	size_t frames_most;

	/* One frame is a still picture. */
	if (gif->ImageCount < 2)
		return 0;

	/* No more frames than the table of delays holds. */
	if ((unsigned)gif->ImageCount > PREVIEW_VIEW_FRAMES_MAX)
		return 0;

	/* The frames' bytes in all, found by dividing so that nothing overflows. */
	pixels = (size_t)gif->SWidth * (size_t)gif->SHeight;
	frames_most = PREVIEW_VIEW_FRAMES_BYTES_MAX / VIEW_GIF_PIXEL_BYTES / pixels;
	if ((size_t)gif->ImageCount > frames_most)
		return 0;

	/* Every frame is kept. */
	return 1;
}

/* Writes the still view of a GIF's first frame on its clear screen; PREVIEW_OK or the exit status. */
static int
view_gif_still(
	GifFileType *gif,
	const struct preview_request *request,
	int output)
{
	struct preview_view_head head;
	struct preview_image picture;
	struct kl_picture first;
	int error;
	int result;

	/* Composes the first frame, with its transparent colour if it has one. */
	error = kl_picture_gif_first(gif, PREVIEW_VIEW_SIDE_MAX, VIEW_GIF_SCREEN_PIXELS, &first);
	if (error == ENOMEM)
		return PREVIEW_NO_MEMORY;
	if (error == E2BIG)
		return PREVIEW_TOO_LARGE;
	if (error != 0)
		return PREVIEW_DAMAGED;

	/* The picture takes the pixels. */
	picture.pixels = first.pixels;
	picture.width = first.width;
	picture.height = first.height;

	/* The file's own size is the screen's. */
	memset(&head, 0, sizeof(head));
	head.file_width = gif->SWidth;
	head.file_height = gif->SHeight;

	/* Made smaller where the limits or the side asked say so. */
	result = view_fit(&picture, request->side);
	if (result != PREVIEW_OK) {
		preview_image_release(&picture);
		return result;
	}

	/* Writes the view of the size reached; the levels replace the picture on the way. */
	head.width = picture.width;
	head.height = picture.height;
	result = view_write_still(&picture, &head, output);
	preview_image_release(&picture);
	if (result != PREVIEW_OK)
		return result;

	/* Succeeded: the still view is written. */
	return PREVIEW_OK;
}

/* Writes the view of every frame of an animated GIF, all halved the same number of times; PREVIEW_OK or the exit status. */
static int
view_gif_animation(
	GifFileType *gif,
	const struct preview_request *request,
	int output)
{
	struct preview_view_head head;
	int width;
	int height;
	int rounds;
	int result;

	/* Counts the halvings until no side is longer than asked (the frames' bytes already bound their pixels). */
	width = gif->SWidth;
	height = gif->SHeight;
	rounds = 0;
	while (request->side > 0 &&
	       (width > request->side || height > request->side)) {
		width = (width + 1) / 2;
		height = (height + 1) / 2;
		rounds++;
	}

	/* The head: the screen's size, the size written, and the frames. */
	memset(&head, 0, sizeof(head));
	head.file_width = gif->SWidth;
	head.file_height = gif->SHeight;
	head.width = width;
	head.height = height;
	head.frames = (unsigned)gif->ImageCount;

	/* Writes what comes before the frames. */
	result = view_gif_head(gif, &head, output);
	if (result != PREVIEW_OK)
		return result;

	/* Composes and writes the frames. */
	result = view_gif_frames(gif, rounds, output);
	if (result != PREVIEW_OK)
		return result;

	/* Succeeded: every frame is written. */
	return PREVIEW_OK;
}

/* Writes an animation's header and the delay of each frame; PREVIEW_OK or the exit status. */
static int
view_gif_head(
	GifFileType *gif,
	const struct preview_view_head *head,
	int output)
{
	unsigned char bytes[PREVIEW_VIEW_HEADER];
	GraphicsControlBlock control;
	unsigned char *delays;
	size_t length;
	unsigned delay;
	unsigned index;
	int error;

	/* Writes the header; the frames were bounded before, so a reader takes the head. */
	error = preview_view_encode(head, bytes);
	if (error != 0)
		return PREVIEW_DAMAGED;
	error = preview_write_all(output, bytes, sizeof(bytes));
	if (error != 0)
		return PREVIEW_NO_OUTPUT;

	/* Makes room for the table of delays. */
	length = (size_t)head->frames * VIEW_GIF_DELAY_BYTES;
	delays = malloc(length);
	if (delays == NULL)
		return PREVIEW_NO_MEMORY;

	/* Fills the table: each delay in milliseconds, little endian. */
	for (index = 0; index < head->frames; index++) {
		/* The GIF gives hundredths of a second in two bytes, so no delay is over PREVIEW_VIEW_DELAY_MAX. */
		view_gif_control(gif, (int)index, &control);
		delay = (unsigned)control.DelayTime * 10U;
		if (delay < PREVIEW_VIEW_DELAY_MIN)
			delay = VIEW_GIF_DELAY_DEFAULT;

		/* The lowest byte first. */
		delays[index * VIEW_GIF_DELAY_BYTES] = (unsigned char)(delay & 0xffU);
		delays[index * VIEW_GIF_DELAY_BYTES + 1U] = (unsigned char)((delay >> 8) & 0xffU);
		delays[index * VIEW_GIF_DELAY_BYTES + 2U] = (unsigned char)((delay >> 16) & 0xffU);
		delays[index * VIEW_GIF_DELAY_BYTES + 3U] = (unsigned char)((delay >> 24) & 0xffU);
	}

	/* Writes the table. */
	error = preview_write_all(output, delays, length);
	free(delays);
	if (error != 0)
		return PREVIEW_NO_OUTPUT;

	/* Succeeded: the frames can follow. */
	return PREVIEW_OK;
}

/* Composes each frame over what the ones before left, writes it and disposes of it; PREVIEW_OK or the exit status. */
static int
view_gif_frames(
	GifFileType *gif,
	int rounds,
	int output)
{
	GraphicsControlBlock control;
	uint32_t *screen;
	uint32_t *saved;
	size_t count;
	int index;
	int result;

	/* The screen the frames are composed on, clear to start with. */
	count = (size_t)gif->SWidth * (size_t)gif->SHeight;
	screen = calloc(count, sizeof(*screen));
	if (screen == NULL)
		return PREVIEW_NO_MEMORY;

	/* The copy of the screen for a frame that DISPOSE_PREVIOUS undoes. */
	saved = malloc(count * sizeof(*saved));
	if (saved == NULL) {
		free(screen);
		return PREVIEW_NO_MEMORY;
	}

	/* Draws, writes and disposes of each frame in turn. */
	result = PREVIEW_OK;
	for (index = 0; index < gif->ImageCount; index++) {
		/* A frame to be undone keeps the screen before it. */
		view_gif_control(gif, index, &control);
		if (control.DisposalMode == DISPOSE_PREVIOUS)
			memcpy(saved, screen, count * sizeof(*saved));

		/* Draws the frame over the screen. */
		kl_picture_gif_draw(gif, index, control.TransparentColor, screen);

		/* Writes the composed frame. */
		result = view_gif_frame(screen, gif->SWidth, gif->SHeight, rounds, output);
		if (result != PREVIEW_OK)
			break;

		/* What the frame leaves for the next one. */
		if (control.DisposalMode == DISPOSE_BACKGROUND)
			view_gif_clear(gif, index, screen);
		else if (control.DisposalMode == DISPOSE_PREVIOUS)
			memcpy(screen, saved, count * sizeof(*screen));
	}

	/* Frees the screens. */
	free(saved);
	free(screen);
	if (result != PREVIEW_OK)
		return result;

	/* Succeeded: every frame is written. */
	return PREVIEW_OK;
}

/* Writes a composed frame, halved rounds times, leaving the screen as it is; PREVIEW_OK or the exit status. */
static int
view_gif_frame(
	uint32_t *screen,
	int width,
	int height,
	int rounds,
	int output)
{
	struct preview_image current;
	struct preview_image shrunk;
	struct preview_image half;
	size_t length;
	int round;
	int error;

	/* Starts from the screen, which is not the frame's to free. */
	current.pixels = screen;
	current.width = width;
	current.height = height;
	memset(&shrunk, 0, sizeof(shrunk));

	/* Halves it, holding only the last half. */
	for (round = 0; round < rounds; round++) {
		error = preview_halve(&current, &half);
		if (error != 0) {
			preview_image_release(&shrunk);
			return PREVIEW_NO_MEMORY;
		}

		/* The half replaces the one before. */
		preview_image_release(&shrunk);
		shrunk = half;
		current = shrunk;
	}

	/* Writes the frame's pixels. */
	length = (size_t)current.width * (size_t)current.height * VIEW_GIF_PIXEL_BYTES;
	error = preview_write_all(output, current.pixels, length);
	preview_image_release(&shrunk);
	if (error != 0)
		return PREVIEW_NO_OUTPUT;

	/* Succeeded: the frame is written. */
	return PREVIEW_OK;
}

/* Reads a frame's control block; a frame without one has no transparent colour, no disposal and no delay. */
static void
view_gif_control(
	GifFileType *gif,
	int index,
	GraphicsControlBlock *control)
{
	int status;

	/* Reads the block. */
	memset(control, 0, sizeof(*control));
	control->TransparentColor = NO_TRANSPARENT_COLOR;
	status = DGifSavedExtensionToGCB(gif, index, control);

	/* A frame without a readable one is drawn over and left, and the delay is the default one. */
	if (status != GIF_OK) {
		control->DisposalMode = DISPOSAL_UNSPECIFIED;
		control->DelayTime = 0;
		control->TransparentColor = NO_TRANSPARENT_COLOR;
	}
}

/* Clears a frame's rectangle of the screen to transparent (DISPOSE_BACKGROUND, as browsers treat it). */
static void
view_gif_clear(
	const GifFileType *gif,
	int index,
	uint32_t *screen)
{
	const GifImageDesc *frame;
	int x;
	int y;

	/* Clears each row of the frame's rectangle that falls on the screen. */
	frame = &gif->SavedImages[index].ImageDesc;
	for (y = frame->Top; y < frame->Top + frame->Height; y++) {
		if (y < 0 || y >= gif->SHeight)
			continue;

		/* Clears the row's part on the screen. */
		for (x = frame->Left; x < frame->Left + frame->Width; x++) {
			/* A part of the rectangle off the screen has nothing to clear. */
			if (x >= 0 && x < gif->SWidth)
				screen[(size_t)y * (size_t)gif->SWidth + (size_t)x] = 0U;
		}
	}
}
