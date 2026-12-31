/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An image's kind from its signature (the image part of the MIME Sniffing
 * standard: the bytes decide, not the Content-Type), the decoder of that
 * kind, and the bitmaps they fill.
 */

#include "image/image.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(__clang__) && __GCC_ATOMIC_LLONG_LOCK_FREE != 2
/*
 * Where an 8-byte atomic is not lock-free (i386), the C library's runtime
 * serializes the image serials under a lock.  Clang notes that such an
 * operation is slower than a lock-free one, which that target accepts.  The
 * serials stay within this process.
 */
#pragma clang diagnostic ignored "-Watomic-alignment"
#endif

/*
 * The serial the next bitmap made gets.  It only increases (from 1, so 0
 * is no bitmap), for the life of the program; any thread takes one with
 * an atomic increment.
 */
static uint64_t img_next_serial = 1;

/*
 * The pixels of a bitmap and how many hold them (the bitmap, and each
 * committed frame that draws it): the last to let go frees them.  A hold may
 * instead keep an owner (release is set, pixels NULL), which the last calls
 * with it: a canvas's frame stands for pixels this way.  refs is changed
 * atomically (frames are let go on other threads than the page's).
 *
 * mip is the lazily published head of the downscaled copy chain, published
 * with a release compare-and-swap and freed when refs reaches zero.  no_mip
 * is set once a hold is prepared for in-place mutation so no downscaled copy
 * is ever built for mutable pixels.
 */
struct img_hold {
	unsigned refs;
	uint32_t *pixels;
	size_t bytes;
	void *owner;
	void (*release)(void *owner);
	struct img_mip *mip;
	int no_mip;
};

static void img_hold_discard_mip(struct img_hold *hold);

static unsigned img_probe_be16(const unsigned char *bytes);
static uint32_t img_probe_be32(const unsigned char *bytes);
static int img_probe_jpeg(const unsigned char *bytes, size_t length, int *width, int *height);
static int img_probe_png(const unsigned char *bytes, size_t length, int *width, int *height);
static int img_probe_gif(const unsigned char *bytes, size_t length, int *width, int *height);

/*
 * Tells an image's kind from its first bytes: JPEG starts with FF D8 FF,
 * PNG with its eight-byte signature, GIF with "GIF87a" or "GIF89a", WebP
 * with "RIFF", four bytes of size and "WEBPVP" (the MIME Sniffing
 * standard's image pattern).
 */
enum img_kind
img_sniff(
	const unsigned char *bytes,
	size_t length)
{
	static const unsigned char png_signature[8] = { 0x89U, 'P', 'N', 'G', 0x0dU, 0x0aU, 0x1aU, 0x0aU };
	int differs;

	/* JPEG's start of image and the first marker's 0xFF. */
	if (length >= 3 && bytes[0] == 0xffU && bytes[1] == 0xd8U && bytes[2] == 0xffU)
		return IMG_JPEG;

	/* PNG's signature. */
	if (length >= sizeof(png_signature)) {
		differs = memcmp(bytes, png_signature, sizeof(png_signature));
		if (differs == 0)
			return IMG_PNG;
	}

	/* GIF's two versions. */
	if (length >= 6) {
		differs = memcmp(bytes, "GIF87a", 6);
		if (differs == 0)
			return IMG_GIF;
		differs = memcmp(bytes, "GIF89a", 6);
		if (differs == 0)
			return IMG_GIF;
	}

	/* WebP's RIFF header and the start of its first chunk's name. */
	if (length >= 14) {
		differs = memcmp(bytes, "RIFF", 4);
		if (differs == 0) {
			differs = memcmp(bytes + 8, "WEBPVP", 6);
			if (differs == 0)
				return IMG_WEBP;
		}
	}

	/* Anything else is not an image the browser decodes. */
	return IMG_UNKNOWN;
}

/*
 * Decodes an image of any kind the browser knows into a bitmap; ENOTSUP
 * for bytes of another kind, EINVAL for an image that cannot be decoded.
 */
int
img_decode(
	const unsigned char *bytes,
	size_t length,
	struct img_bitmap *bitmap)
{
	enum img_kind kind;
	int error;

	/* The kind decides the decoder. */
	wb_stats_add(WB_STAT_IMAGE_DECODES_COUNT, 1);
	memset(bitmap, 0, sizeof(*bitmap));
	kind = img_sniff(bytes, length);

	/* Decide by the kind. */
	switch (kind) {
	case IMG_JPEG:
		error = img_decode_jpeg(bytes, length, bitmap);
		break;
	case IMG_PNG:
		error = img_decode_png(bytes, length, bitmap);
		break;
	case IMG_GIF:
		error = img_decode_gif(bytes, length, bitmap);
		break;
	case IMG_WEBP:
		error = img_decode_webp(bytes, length, bitmap);
		break;
	default:
		error = ENOTSUP;
		break;
	}

	/* Reports why the image could not be decoded. */
	if (error != 0)
		return error;

	/* Succeeded: the bitmap holds the image. */
	return 0;
}

/*
 * Reads an image's size from its first bytes alone, with no pixels decoded:
 * the Y and X of a JPEG's frame header (SOFn), the IHDR of a PNG, the logical
 * screen of a GIF and the headers of a WebP, with a JPEG's sides changed
 * round when its EXIF orientation turns it a quarter.  Reports 0 and the size;
 * ENOTSUP for bytes of another kind (and for a GIF whose logical screen is
 * empty, which the decoder sizes by its first image instead); EINVAL for a
 * header that is cut short or damaged, or that gives no size or one over
 * IMG_PIXELS_MAX pixels.  The width and the height are left alone unless it
 * reports 0.
 */
int
img_probe(
	const unsigned char *bytes,
	size_t length,
	int *width,
	int *height)
{
	enum img_kind kind;
	size_t count;
	int orientation;
	int turned;
	int wide;
	int high;
	int error;

	/* The kind decides the reader. */
	wide = 0;
	high = 0;
	kind = img_sniff(bytes, length);
	switch (kind) {
	case IMG_JPEG:
		error = img_probe_jpeg(bytes, length, &wide, &high);
		break;
	case IMG_PNG:
		error = img_probe_png(bytes, length, &wide, &high);
		break;
	case IMG_GIF:
		error = img_probe_gif(bytes, length, &wide, &high);
		break;
	case IMG_WEBP:
		error = img_probe_webp(bytes, length, &wide, &high);
		break;
	default:
		error = ENOTSUP;
		break;
	}
	if (error != 0)
		return error;

	/* A JPEG that its EXIF orientation turns a quarter is decoded with its sides changed round. */
	if (kind == IMG_JPEG) {
		orientation = img_jpeg_orientation(bytes, length);
		if (orientation >= 5) {
			turned = wide;
			wide = high;
			high = turned;
		}
	}

	/* A size with pixels, and not more than the decoders take. */
	if (wide <= 0 || high <= 0)
		return EINVAL;
	count = (size_t)wide * (size_t)high;
	if (count > IMG_PIXELS_MAX)
		return EINVAL;

	/* Succeeded: the size the decoder would give the bitmap. */
	*width = wide;
	*height = high;
	return 0;
}

/*
 * Frees a bitmap's pixels (or lets go of the frame that stands for them).
 * A canvas's record is its surface's, which ends it before this.
 */
void
img_bitmap_release(
	struct img_bitmap *bitmap)
{
	/* The pixels (held ones when nobody else holds them), and nothing left behind. */
	if (bitmap->hold != NULL)
		img_hold_release(bitmap->hold);
	else
		free(bitmap->pixels);
	memset(bitmap, 0, sizeof(*bitmap));
}

/*
 * Allocates a bitmap of a size, every pixel transparent; EINVAL for a
 * size that is empty or larger than the decoders take.
 */
int
img_bitmap_create(
	struct img_bitmap *bitmap,
	int width,
	int height)
{
	struct img_hold *hold;
	uint32_t *pixels;
	size_t count;
	int error;

	/* The size and the serial, with no pixels yet. */
	error = img_bitmap_shape(bitmap, width, height);
	if (error != 0)
		return error;

	/* The pixels, cleared, and their hold; a failure leaves the bitmap empty. */
	count = (size_t)width * (size_t)height;
	hold = calloc(1, sizeof(*hold));
	if (hold == NULL) {
		memset(bitmap, 0, sizeof(*bitmap));
		return ENOMEM;
	}
	pixels = calloc(count, sizeof(uint32_t));
	if (pixels == NULL) {
		free(hold);
		memset(bitmap, 0, sizeof(*bitmap));
		return ENOMEM;
	}
	hold->refs = 1U;
	hold->pixels = pixels;
	hold->bytes = count * sizeof(uint32_t);
	wb_stats_memory_add(WB_MEMORY_IMAGE, (int64_t)hold->bytes);
	wb_stats_add(WB_STAT_IMAGE_COUNT, 1);

	/* Succeeded: the bitmap is transparent, and its pixels are its own. */
	bitmap->pixels = pixels;
	bitmap->hold = hold;
	return 0;
}

/*
 * Gives a bitmap a size, a serial no other bitmap has and its lineage, with
 * no pixels and no hold; EINVAL for a size that is empty or larger than the
 * decoders take.  Every other field is 0.
 */
int
img_bitmap_shape(
	struct img_bitmap *bitmap,
	int width,
	int height)
{
	size_t count;

	/* A size with pixels, and not too many. */
	memset(bitmap, 0, sizeof(*bitmap));
	if (width <= 0 || height <= 0)
		return EINVAL;
	count = (size_t)width * (size_t)height;
	if (count > IMG_PIXELS_MAX)
		return EINVAL;

	/* Succeeded: the bitmap has its size and a new serial, which starts its lineage. */
	bitmap->width = width;
	bitmap->height = height;
	bitmap->serial = portable_atomic_fetch_add(&img_next_serial, 1U, PORTABLE_RELAXED);
	bitmap->lineage = bitmap->serial;
	return 0;
}

/*
 * Lets go of a bitmap's pixels and of the frame that stands for them: its
 * size, its serial, its lineage and its changes stay.  The record of a canvas
 * is its surface's and is not touched.
 */
void
img_bitmap_drop_pixels(
	struct img_bitmap *bitmap)
{
	/* Held pixels and frames go by their hold; an arena's bitmap without one is freed as img_bitmap_release frees it. */
	if (bitmap->hold != NULL)
		img_hold_release(bitmap->hold);
	else
		free(bitmap->pixels);
	bitmap->pixels = NULL;
	bitmap->hold = NULL;
	bitmap->drawn = NULL;
	bitmap->shared = NULL;
}

/*
 * Takes the next serial, which no bitmap has and no other call gives; any
 * thread may call.
 */
uint64_t
img_serial_next(
	void)
{
	uint64_t serial;

	/* The next one (it only grows). */
	serial = portable_atomic_fetch_add(&img_next_serial, 1U, PORTABLE_RELAXED);
	return serial;
}

/*
 * Gives a bitmap whose pixels were drawn again a new serial (a video's
 * picture), so that a GPU takes its pixels anew.  Any downscaled copy held
 * solely by this bitmap is discarded before or after mutation and further
 * copies on the same hold are disallowed.
 */
void
img_bitmap_renew(
	struct img_bitmap *bitmap)
{
	unsigned refs;

	/* A serial no other bitmap has. */
	bitmap->serial = img_serial_next();

	/* Discards any downscaled copy when no other frame shares this hold. */
	if (bitmap->hold != NULL) {
		refs = portable_atomic_load(&bitmap->hold->refs, PORTABLE_ACQUIRE);
		if (refs == 1U)
			img_hold_discard_mip(bitmap->hold);
	}
}

/*
 * Makes a bitmap's pixels its own before it is drawn into again: pixels a
 * committed frame holds too are copied into new ones (the frame keeps the
 * old).  Any downscaled copy on a solely owned hold is discarded and further
 * copies are disallowed on the writable hold.  Reports 0, ENOMEM, or EINVAL
 * for a hold without pixels (the bitmap is unchanged).
 */
int
img_bitmap_writable(
	struct img_bitmap *bitmap)
{
	struct img_hold *hold;
	uint32_t *pixels;
	size_t count;
	unsigned refs;

	/* A hold without pixels (a canvas's frame) has no picture to write on. */
	if (bitmap->pixels == NULL && bitmap->hold != NULL)
		return EINVAL;

	/* Pixels nobody else holds are the bitmap's already; drop any cached copy before mutation. */
	if (bitmap->hold == NULL)
		return 0;
	refs = portable_atomic_load(&bitmap->hold->refs, PORTABLE_ACQUIRE);
	if (refs == 1U) {
		img_hold_discard_mip(bitmap->hold);
		return 0;
	}

	/* New pixels with the same picture, and their hold. */
	count = (size_t)bitmap->width * (size_t)bitmap->height;
	hold = malloc(sizeof(*hold));
	pixels = malloc(count * sizeof(uint32_t));
	if (hold == NULL || pixels == NULL) {
		free(hold);
		free(pixels);
		return ENOMEM;
	}
	memcpy(pixels, bitmap->pixels, count * sizeof(uint32_t));
	hold->refs = 1U;
	hold->pixels = pixels;
	hold->bytes = count * sizeof(uint32_t);
	hold->owner = NULL;
	hold->release = NULL;
	hold->mip = NULL;
	hold->no_mip = 1;
	wb_stats_memory_add(WB_MEMORY_IMAGE, (int64_t)hold->bytes);
	wb_stats_add(WB_STAT_IMAGE_COUNT, 1);

	/* The bitmap's hold on the old pixels ends. */
	img_hold_release(bitmap->hold);
	bitmap->hold = hold;
	bitmap->pixels = pixels;

	/* Succeeded: the pixels are the bitmap's alone. */
	return 0;
}

/* Tells whether another than the bitmap holds its pixels too (a committed frame): drawing into them would change what it shows. */
int
img_bitmap_shared(
	const struct img_bitmap *bitmap)
{
	/* An arena's bitmap is nobody else's. */
	if (bitmap->hold == NULL)
		return 0;
	return portable_atomic_load(&bitmap->hold->refs, PORTABLE_ACQUIRE) != 1U;
}

/* Holds a bitmap's pixels (NULL for a bitmap without a hold, whose pixels live as long as their arena). */
struct img_hold *
img_hold_retain(
	const struct img_bitmap *bitmap)
{
	/* An arena's bitmap has nothing to hold. */
	if (bitmap->hold == NULL)
		return NULL;

	/* One hold more. */
	portable_atomic_fetch_add(&bitmap->hold->refs, 1U, PORTABLE_RELAXED);
	return bitmap->hold;
}

/*
 * Makes a hold on no pixels, held once by the caller, whose last holder to
 * let go calls release with owner.  Returns NULL when memory is short (owner
 * stays the caller's).
 */
struct img_hold *
img_hold_owned(
	void *owner,
	void (*release)(void *owner))
{
	struct img_hold *hold;

	/* The record of the hold; it holds no pixels and no bytes of them. */
	hold = calloc(1, sizeof(*hold));
	if (hold == NULL)
		return NULL;
	hold->refs = 1U;
	hold->owner = owner;
	hold->release = release;

	/* Succeeded: the caller holds the owner through the hold. */
	return hold;
}

/* Lets go of a hold on pixels or an owner (NULL is nothing); the last frees them. */
void
img_hold_release(
	struct img_hold *hold)
{
	unsigned refs;

	/* Nothing held. */
	if (hold == NULL)
		return;

	/* One hold less; others still hold them. */
	refs = portable_atomic_sub_fetch(&hold->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The last: an owner goes its own way. */
	if (hold->release != NULL) {
		hold->release(hold->owner);
		free(hold);
		return;
	}

	/* The pixels and any downscaled copies go together. */
	img_mip_release(hold->mip);
	wb_stats_memory_add(WB_MEMORY_IMAGE, -(int64_t)hold->bytes);
	wb_stats_add(WB_STAT_IMAGE_COUNT, -1);
	free(hold->pixels);
	free(hold);
}

/*
 * Returns the address of the mip chain head stored on a hold.
 *
 * Callers publish and read levels through atomic operations on this slot.
 */
struct img_mip **
img_hold_mip_slot(
	struct img_hold *hold)
{
	/* Reports the hold's mip slot. */
	return &hold->mip;
}

/*
 * Reports whether a hold owns immutable pixels matching the given pointer
 * and allows downscaled copies to be attached to it.
 */
int
img_hold_allows_mip(
	const struct img_hold *hold,
	const uint32_t *pixels)
{
	int disallowed;

	/* An owner hold or one without matching pixels cannot carry mips. */
	if (hold == NULL || hold->release != NULL || hold->pixels == NULL)
		return 0;
	if (hold->pixels != pixels)
		return 0;

	/* Mutable holds never generate downscaled copies. */
	disallowed = portable_atomic_load(&hold->no_mip, PORTABLE_RELAXED);
	if (disallowed != 0)
		return 0;

	/* Succeeded: downscaled copies are allowed on this hold. */
	return 1;
}

/*
 * Reports whether an image MIME type string is supported by the decoders.
 *
 * Parameters after a semicolon and surrounding ASCII whitespace are ignored; an
 * empty type string is accepted for HTML source attribute matching.
 */
int
img_type_supported(
	const char *type)
{
	static const char *const supported[] = {
		"image/png", "image/apng", "image/jpeg", "image/gif", "image/webp", "image/svg+xml"
	};
	size_t length;
	size_t index;
	size_t at;
	size_t start;

	/* Rejects a missing string. */
	if (type == NULL)
		return 0;

	/* Strips leading whitespace and MIME parameters after a semicolon. */
	start = 0;
	while (type[start] == ' ' || type[start] == '\t' || type[start] == '\n' || type[start] == '\r' || type[start] == '\f')
		start++;
	length = start;
	while (type[length] != '\0' && type[length] != ';')
		length++;
	while (length > start && (type[length - 1U] == ' ' || type[length - 1U] == '\t' || type[length - 1U] == '\n' ||
	    type[length - 1U] == '\r' || type[length - 1U] == '\f'))
		length--;
	if (length == start)
		return 1;

	/* Matches one of the supported image MIME types case-insensitively. */
	for (index = 0; index < sizeof(supported) / sizeof(supported[0]); index++) {
		if (strlen(supported[index]) != length - start)
			continue;
		for (at = 0; at < length - start; at++) {
			if (tolower((unsigned char)type[start + at]) != supported[index][at])
				break;
		}
		if (at == length - start)
			return 1;
	}

	/* Reports an unsupported MIME type. */
	return 0;
}

/* Discards any mip chain on a solely owned hold and prevents future creation. */
static void
img_hold_discard_mip(
	struct img_hold *hold)
{
	struct img_mip *mip;

	/* Marks the hold mutable so no future downscale builds a copy on it. */
	portable_atomic_store(&hold->no_mip, 1, PORTABLE_RELAXED);

	/* Frees any existing chain; caller verified refs == 1. */
	mip = portable_atomic_exchange(&hold->mip, (struct img_mip *)NULL, PORTABLE_ACQ_REL);
	if (mip != NULL)
		img_mip_release(mip);
}

/* Reads a big-endian 16-bit number. */
static unsigned
img_probe_be16(
	const unsigned char *bytes)
{
	unsigned value;

	/* The high byte first. */
	value = ((unsigned)bytes[0] << 8) | (unsigned)bytes[1];
	return value;
}

/* Reads a big-endian 32-bit number. */
static uint32_t
img_probe_be32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* The high byte first. */
	value = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
	return value;
}

/*
 * A JPEG's size: the markers are walked from the start of image to the first
 * frame header (SOF0-3, 5-7, 9-11 and 13-15; not DHT, JPG or DAC, which sit in
 * the same range).  A scan or the end of the image before a frame header, a
 * segment that is cut short, and a height of zero (the height comes later, in
 * a DNL segment) are EINVAL.
 */
static int
img_probe_jpeg(
	const unsigned char *bytes,
	size_t length,
	int *width,
	int *height)
{
	size_t position;
	size_t segment;
	unsigned marker;
	unsigned wide;
	unsigned high;

	/* Past the start of image (the sniffer saw it). */
	position = 2;
	for (;;) {
		/* A marker starts with 0xFF (libjpeg too skips other bytes before it), which may be repeated as fill. */
		while (position < length && bytes[position] != 0xffU)
			position++;
		while (position < length && bytes[position] == 0xffU)
			position++;
		if (position >= length)
			return EINVAL;
		marker = bytes[position];
		position++;

		/* A stuffed zero is no marker; markers with no segment after them. */
		if (marker == 0x00U)
			continue;
		if (marker == 0x01U || (marker >= 0xd0U && marker <= 0xd8U))
			continue;

		/* The end of the image, or a scan, before any frame header. */
		if (marker == 0xd9U || marker == 0xdaU)
			return EINVAL;

		/* The segment's length covers its own two bytes. */
		if (length - position < 2U)
			return EINVAL;
		segment = (size_t)img_probe_be16(bytes + position);
		if (segment < 2U || segment > length - position)
			return EINVAL;

		/* A frame header: precision, Y, X and the components. */
		if (marker >= 0xc0U && marker <= 0xcfU && marker != 0xc4U && marker != 0xc8U && marker != 0xccU) {
			if (segment < 8U)
				return EINVAL;
			high = img_probe_be16(bytes + position + 3U);
			wide = img_probe_be16(bytes + position + 5U);
			if (high == 0U || wide == 0U)
				return EINVAL;
			*width = (int)wide;
			*height = (int)high;
			return 0;
		}

		/* Any other segment is skipped. */
		position += segment;
	}
}

/*
 * A PNG's size: the IHDR chunk comes first, after the signature, with the
 * width and the height as big-endian 32-bit numbers.  Another first chunk, or
 * a number of 2^31 or more (which the format forbids), is EINVAL.
 */
static int
img_probe_png(
	const unsigned char *bytes,
	size_t length,
	int *width,
	int *height)
{
	uint32_t chunk;
	uint32_t wide;
	uint32_t high;
	int differs;

	/* The signature, the chunk's length and name, and the eight bytes of size. */
	if (length < 24U)
		return EINVAL;
	chunk = img_probe_be32(bytes + 8);
	if (chunk != 13U)
		return EINVAL;
	differs = memcmp(bytes + 12, "IHDR", 4);
	if (differs != 0)
		return EINVAL;

	/* The size. */
	wide = img_probe_be32(bytes + 16);
	high = img_probe_be32(bytes + 20);
	if (wide == 0U || high == 0U || wide > 0x7fffffffU || high > 0x7fffffffU)
		return EINVAL;
	*width = (int)wide;
	*height = (int)high;
	return 0;
}

/*
 * A GIF's size: the logical screen's width and height, little-endian 16-bit
 * numbers after the six bytes of signature.  A screen with no size is ENOTSUP,
 * as the decoder then takes the first image's reach, which the header does
 * not tell.
 */
static int
img_probe_gif(
	const unsigned char *bytes,
	size_t length,
	int *width,
	int *height)
{
	unsigned wide;
	unsigned high;

	/* The logical screen descriptor. */
	if (length < 10U)
		return EINVAL;

	/* The size, low byte first. */
	wide = (unsigned)bytes[6] | ((unsigned)bytes[7] << 8);
	high = (unsigned)bytes[8] | ((unsigned)bytes[9] << 8);
	if (wide == 0U || high == 0U)
		return ENOTSUP;
	*width = (int)wide;
	*height = (int)high;
	return 0;
}
