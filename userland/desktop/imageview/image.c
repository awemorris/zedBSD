/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The images of Image Viewer: a PNG, a JPEG or a GIF (every frame of an
 * animated one), as premultiplied 0xAARRGGBB words.  The kind is told by the
 * file's first bytes, not by its name.
 *
 * The viewer decodes none of them itself: keiland-preview, a helper that can
 * do nothing but compute, decodes the file (--view), and the pixels held here
 * are a copy of what it wrote, in one piece (struct preview_view).  The helper
 * turns a JPEG as its EXIF orientation says, halves an image larger than the
 * viewer keeps (a side longer than the presenter's largest texture, or more
 * pixels than a view may have) and makes a still image's levels of halves for
 * showing it small without shimmering.  What it wrote is not trusted: every
 * number of it is checked before memory is taken for it.
 *
 * Transparent parts stay transparent in the pixels kept (a copy of the image
 * has them too); they are laid over a light checkerboard only as the image is
 * shown (iv_image_shown()).
 */

#include "imageview.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* The checkerboard under transparent parts: its square's side and its two colours (opaque 0xRRGGBB). */
#define IMAGE_CHECKER_SIDE	8
#define IMAGE_CHECKER_LIGHT	0xf2f4f7U
#define IMAGE_CHECKER_DARK	0xe3e7ecU

/*
 * The kind of file an image is, told by its first bytes.
 *
 * The kind gives the format's name and the words for a damaged file;
 * UNREADABLE and OTHER are refused without starting the helper.
 */
enum image_kind {
	IMAGE_KIND_UNREADABLE,
	IMAGE_KIND_OTHER,
	IMAGE_KIND_PNG,
	IMAGE_KIND_JPEG,
	IMAGE_KIND_GIF
};

static enum image_kind image_kind(const char *path, const char **format, int *error);
static int image_take(struct iv_image *image);
static void image_refuse_load(struct iv_image *image, int status, int error);
static const char *image_damaged_reason(const char *format);
static void image_refuse(struct iv_image *image, int error, const char *reason);

/*
 * Starts reading the image in a file, no larger than max_dimension on either
 * side (0, or more than the largest side a view has: no limit on a side),
 * without waiting for it.
 *
 * Returns 0 with the helper reading it, which iv_image_follow follows, or an
 * errno value with image->error and image->reason saying why (the image is
 * then empty but still has its path, and may be freed as usual, and nothing
 * is pending).
 */
int
iv_image_begin(
	struct iv_image *image,
	const char *path,
	int max_dimension,
	struct preview_pending *pending)
{
	struct preview_request request;
	enum image_kind kind;
	int error;

	/* Nothing read and nothing pending yet; the path is kept even when reading fails.  The time it takes is logged. */
	memset(image, 0, sizeof(*image));
	preview_view_init(&image->view);
	memset(pending, 0, sizeof(*pending));
	snprintf(image->path, sizeof(image->path), "%s", path);
	image->started = iv_clock();

	/* The kind of image, by the file's first bytes. */
	error = 0;
	kind = image_kind(path, &image->format, &error);

	/* A file that cannot be read, or is of another kind, is refused without a helper. */
	switch (kind) {
	case IMAGE_KIND_UNREADABLE:
		image_refuse(image, error, "The file cannot be read");
		return image->error;
	case IMAGE_KIND_OTHER:
		image_refuse(image, EINVAL, "This is not a PNG, JPEG or GIF image");
		return image->error;
	default:
		break;
	}

	/* Every pixel of it, its longest side limited where the presenter asks. */
	memset(&request, 0, sizeof(request));
	request.view = 1;
	if (max_dimension > 0 && max_dimension <= PREVIEW_VIEW_SIDE_MAX)
		request.side = max_dimension;

	/* Starts the helper on it.  EINVAL is an input that is no longer a regular file. */
	error = preview_picture_begin(image->path, &request, pending);
	if (error == EINVAL) {
		image_refuse(image, error, "The file cannot be read");
		return image->error;
	} else if (error != 0) {
		image_refuse(image, error, "The image could not be read");
		return image->error;
	}

	/* Succeeded: the image is being read. */
	return 0;
}

/*
 * Looks at the image being read (iv_image_begin) without waiting.
 *
 * Returns 0 while the helper runs or its pixels are still being copied; 1
 * when it is done, with image->error 0 and the image ready to show, or
 * image->error and image->reason saying why there is none (the image is then
 * empty).  An image that reported 1 is not followed again.
 */
int
iv_image_follow(
	struct iv_image *image,
	struct preview_pending *pending)
{
	uint64_t elapsed;
	int done;
	int error;

	/* The helper, then the copy of what it wrote, a piece at each look. */
	done = preview_view_follow(pending, &image->view, &error);
	if (!done)
		return 0;

	/* No pixels: why, by how the helper ended. */
	if (error != 0) {
		image_refuse_load(image, pending->job.status, error);
		return 1;
	}

	/* The pixels and the sizes become the image's. */
	error = image_take(image);
	if (error != 0) {
		iv_image_free(image);
		image_refuse(image, error, "There is not enough memory for this image");
		return 1;
	}

	/* Logs the image read and the time it took. */
	elapsed = iv_clock() - image->started;
	iv_log("IMAGE path=%s format=%s width=%d height=%d file=%dx%d levels=%lu frames=%lu ms=%llu",
	       image->path,
	       image->format,
	       image->width,
	       image->height,
	       image->file_width,
	       image->file_height,
	       (unsigned long)image->level_count,
	       (unsigned long)image->frame_count,
	       (unsigned long long)elapsed);

	/* Succeeded: the image can be shown. */
	return 1;
}

/*
 * Frees an image's pixels, levels and frames, and leaves it empty (its
 * path and its reason, if any, stay).
 */
void
iv_image_free(
	struct iv_image *image)
{
	/* The tables of the frames and their delays. */
	free(image->frames);
	free(image->delays);

	/* Every pixel of every level and frame is in the view's one piece of memory. */
	preview_view_release(&image->view);

	/* Nothing is left to show. */
	memset(image->levels, 0, sizeof(image->levels));
	image->level_count = 0;
	image->frames = NULL;
	image->delays = NULL;
	image->frame_count = 0;
	image->width = 0;
	image->height = 0;
}

/*
 * Reports how a pixel of an image (premultiplied) is shown at its place in
 * the image: as it is when opaque, otherwise over the checkerboard's square
 * there, opaque.  The image's own pixels keep their transparency.
 */
uint32_t
iv_image_shown(
	uint32_t pixel,
	int x,
	int y)
{
	uint32_t square;
	uint32_t alpha;
	uint32_t out;
	int channel;

	/* Nothing shows through an opaque pixel. */
	alpha = pixel >> 24;
	if (alpha == 255U)
		return pixel;

	/* The square under it: light and dark alternate along both axes. */
	square = IMAGE_CHECKER_LIGHT;
	if (((x / IMAGE_CHECKER_SIDE) + (y / IMAGE_CHECKER_SIDE)) % 2 != 0)
		square = IMAGE_CHECKER_DARK;

	/* Each colour: the pixel's plus what it lets through of the square. */
	out = 0xff000000U;
	for (channel = 0; channel < 3; channel++) {
		out |= (((pixel >> (channel * 8)) & 0xffU) +
		    (((square >> (channel * 8)) & 0xffU) * (255U - alpha) + 127U) / 255U) << (channel * 8);
	}

	/* Reports the pixel over its square. */
	return out;
}

/*
 * Tells whether a file name is one the viewer shows (by its extension,
 * any case): 1 for .png, .jpg, .jpeg, .jpe and .gif, 0 otherwise.
 */
int
iv_image_is_name(
	const char *name)
{
	static const char *const extensions[] = { ".png", ".jpg", ".jpeg", ".jpe", ".gif" };
	const char *dot;
	size_t index;
	int match;

	/* The last dot starts the extension; a hidden file's leading dot does not. */
	dot = strrchr(name, '.');
	if (dot == NULL || dot == name)
		return 0;

	/* Compares it with each extension shown. */
	for (index = 0; index < sizeof(extensions) / sizeof(extensions[0]); index++) {
		/* The extension, in any case. */
		match = strcasecmp(dot, extensions[index]);
		if (match == 0)
			return 1;
	}

	/* Another kind of file. */
	return 0;
}

/* Tells the kind of image by the file's first bytes; an unreadable file leaves its errno value in *error. */
static enum image_kind
image_kind(
	const char *path,
	const char **format,
	int *error)
{
	static const unsigned char png[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
	unsigned char head[8];
	struct stat status;
	ssize_t count;
	int regular;
	int result;
	int match;
	int fd;

	/* Opens the file without waiting for a FIFO's writer; a file that cannot be opened is unreadable, never a success. */
	*format = "unknown";
	fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		*error = errno;
		if (*error == 0)
			*error = EIO;
		return IMAGE_KIND_UNREADABLE;
	}

	/* Only a regular file has an image in it: a directory, a FIFO or a device is not read. */
	result = fstat(fd, &status);
	regular = 0;
	if (result == 0 && S_ISREG(status.st_mode))
		regular = 1;
	if (!regular) {
		(void)close(fd);
		*error = EINVAL;
		return IMAGE_KIND_UNREADABLE;
	}

	/* Reads the first eight bytes, which tell every kind shown. */
	memset(head, 0, sizeof(head));
	count = read(fd, head, sizeof(head));
	if (count < 0) {
		*error = errno;
		(void)close(fd);
		return IMAGE_KIND_UNREADABLE;
	}

	/* The bytes are all that was wanted of the file. */
	(void)close(fd);

	/* PNG's signature. */
	match = memcmp(head, png, sizeof(png));
	if (count == (ssize_t)sizeof(head) && match == 0) {
		*format = "PNG";
		return IMAGE_KIND_PNG;
	}

	/* A JPEG starts with SOI and another marker. */
	if (count >= 3 &&
	    head[0] == 0xff &&
	    head[1] == 0xd8 &&
	    head[2] == 0xff) {
		*format = "JPEG";
		return IMAGE_KIND_JPEG;
	}

	/* A GIF starts GIF87a or GIF89a. */
	match = memcmp(head, "GIF8", 4U);
	if (count >= 6 && match == 0) {
		*format = "GIF";
		return IMAGE_KIND_GIF;
	}

	/* Another kind of file. */
	return IMAGE_KIND_OTHER;
}

/* Makes the view's parts the image's levels, or its frames and their delays; 0, or ENOMEM. */
static int
image_take(
	struct iv_image *image)
{
	const struct preview_view_head *head;
	struct iv_level *level;
	unsigned parts;
	unsigned index;
	int width;
	int height;

	/* The sizes, which the reading checked. */
	head = &image->view.head;
	image->width = head->width;
	image->height = head->height;
	image->file_width = head->file_width;
	image->file_height = head->file_height;
	parts = preview_view_parts(head);

	/* A still image's parts are its levels of halves, which point into the view. */
	if (head->frames == 0U) {
		for (index = 0; index < parts; index++) {
			level = &image->levels[index];
			level->pixels = preview_view_pixels(&image->view, index, &level->width, &level->height);
		}

		/* Succeeded: every level is the image's. */
		image->level_count = parts;
		return 0;
	}

	/* The table of the composed frames. */
	image->frames = calloc(parts, sizeof(image->frames[0]));
	if (image->frames == NULL)
		return ENOMEM;

	/* The table of the frames' delays. */
	image->delays = calloc(parts, sizeof(image->delays[0]));
	if (image->delays == NULL)
		return ENOMEM;

	/* Each frame, in the view, and how long it is shown. */
	for (index = 0; index < parts; index++) {
		image->frames[index] = preview_view_pixels(&image->view, index, &width, &height);
		image->delays[index] = preview_view_delay(&image->view, index);
	}

	/* The frames are counted once they are all there. */
	image->frame_count = parts;

	/* An animated image's level 0 is its first frame, and it has no further levels. */
	image->levels[0].pixels = image->frames[0];
	image->levels[0].width = head->width;
	image->levels[0].height = head->height;
	image->level_count = 1;

	/* Succeeded: the frames are the image's. */
	return 0;
}

/* Records why the helper gave no pixels, from its exit status (PREVIEW_*) and the errno value of the reading. */
static void
image_refuse_load(
	struct iv_image *image,
	int status,
	int error)
{
	const char *reason;

	/* How the helper ended says what is wrong with the file; other endings keep the errno value. */
	switch (status) {
	case PREVIEW_UNKNOWN:
		image_refuse(image, EINVAL, "This is not a PNG, JPEG or GIF image");
		break;
	case PREVIEW_DAMAGED:
		reason = image_damaged_reason(image->format);
		image_refuse(image, EINVAL, reason);
		break;
	case PREVIEW_UNSUPPORTED:
		/* Only a PNG with an interlacing libpng does not read ends so. */
		image_refuse(image, ENOTSUP, "Interlaced PNG images are not supported");
		break;
	case PREVIEW_TOO_LARGE:
		image_refuse(image, E2BIG, "The image is too large");
		break;
	case PREVIEW_NO_MEMORY:
	case PREVIEW_NO_OUTPUT:
		image_refuse(image, ENOMEM, "There is not enough memory for this image");
		break;
	case PREVIEW_OK:
		/* The helper ended well: either the viewer has no memory for the copy, or what was written is not a view. */
		if (error == ENOMEM)
			image_refuse(image, error, "There is not enough memory for this image");
		else
			image_refuse(image, error, "The image could not be read");
		break;
	default:
		/* A signal, the helper's time being up, or a helper that could not run. */
		image_refuse(image, error, "The image could not be read");
		break;
	}
}

/* Gives the words for a damaged file of a format (image->format). */
static const char *
image_damaged_reason(
	const char *format)
{
	int differs;

	/* A PNG's. */
	differs = strcmp(format, "PNG");
	if (differs == 0)
		return "The PNG image is damaged";

	/* A GIF's. */
	differs = strcmp(format, "GIF");
	if (differs == 0)
		return "The GIF image is damaged";

	/* A JPEG's, which may also be of a kind that is not read. */
	return "The JPEG image is damaged or of a kind not supported";
}

/* Records why an image is empty: an errno value (never 0) and the reason in the viewer's words. */
static void
image_refuse(
	struct iv_image *image,
	int error,
	const char *reason)
{
	/* A failure is never 0. */
	if (error == 0)
		error = EIO;

	/* The error and its reason, for the card that says the image cannot be shown. */
	image->error = error;
	snprintf(image->reason, sizeof(image->reason), "%s", reason);
	iv_log("IMAGE refused path=%s error=%d reason=%s", image->path, error, reason);
}
