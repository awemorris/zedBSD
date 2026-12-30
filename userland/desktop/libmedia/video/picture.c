/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Linear video pictures and their CPU scaler; image tiling remains entirely inside the Vulkan implementation. */
#include "picture.h"
#include "userland/desktop/libmedia/media-decoder.h"
#include "userland/desktop/libmedia/media-os.h"
#include "picture-neon.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* One decoder's reusable picture storage; live includes checked-out pictures and its idle list. */
struct media_picture_pool {
	struct media_os_mutex lock;
	struct media_picture *idle;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	unsigned live;
	unsigned free_count;
	unsigned free_max;
	int closed;
	/* The pool's pictures hold GPU images and have no pixels of their own (ws236-p011). */
	int gpu;
};

/* Scaler-owned horizontal mapping and two converted row caches, independent of any decoder lifetime. */
struct picture_scaler {
	unsigned *indices;
	unsigned *fractions;
	uint32_t *rows;
	uint32_t source_width;
	int width;
};

/* Integer colour contributions, constructed once and immutable for all simultaneous video decoders. */
static int32_t picture_colours[3][2][5][256];

#ifdef MEDIA_PICTURE_NEON
/* The same contributions as factors for the NEON conversion, constructed with the tables. */
static struct media_picture_factors picture_factors[3][2];
#endif

/* Publishes mathematical colour coefficients before any picture is scaled. */
static struct media_os_once picture_once = MEDIA_OS_ONCE_INIT;

static void picture_initialize(void);
#ifdef MEDIA_PICTURE_NEON
static void picture_factor(struct media_picture_factors *factors, unsigned index, double coefficient);
#endif
static void picture_release(struct media_picture *picture);
static void gpu_slots_release(struct media_gpu_slots *slots, unsigned slot);
static void picture_pool_destroy(struct media_picture_pool *pool);
static void picture_convert_row(const struct media_picture *picture, uint32_t y, uint32_t *pixels);
static void picture_blend_row(const uint32_t *top_row, const uint32_t *bottom_row, const unsigned *indices, const unsigned *fractions, unsigned fraction, uint32_t width, uint32_t *pixels);
static uint32_t picture_pixel(const struct media_picture *picture, uint32_t x, uint32_t y);
static unsigned picture_clamp(int32_t value);
static uint32_t picture_blend(uint32_t a, uint32_t b, unsigned fraction);
static int picture_scaler_prepare(struct picture_scaler *scaler, uint32_t source_width, int width);
static const uint32_t *picture_scaler_row(struct picture_scaler *scaler, const struct media_picture *picture, uint32_t y, uint32_t converted[2]);

/*
 * Create a pool whose visible dimensions and even NV12 pitch are fixed for its lifetime.
 */
struct media_picture_pool *
media_picture_pool_create(
	uint32_t width,
	uint32_t height,
	unsigned free_max)
{
	struct media_picture_pool *pool;
	int error;

	/* The bounded CPU picture size also keeps every NV12 allocation and scaler arithmetic representable. */
	if (width == 0U || width > 8192U)
		return NULL;
	if (height == 0U || height > 8192U)
		return NULL;
	pool = calloc(1U, sizeof(*pool));
	if (pool == NULL)
		return NULL;
	error = media_os_mutex_init(&pool->lock);
	if (error != 0) {
		free(pool);
		return NULL;
	}

	/* Empty pools own no pixel allocation until the first decode completes. */
	pool->width = width;
	pool->height = height;
	pool->pitch = (width + 1U) & ~1U;
	pool->free_max = free_max;
	return pool;
}

/*
 * Creates a pool of pictures the GPU holds, which have no pixels of their own.
 */
struct media_picture_pool *
media_picture_pool_create_gpu(
	uint32_t width,
	uint32_t height,
	unsigned free_max)
{
	struct media_picture_pool *pool;

	/* An ordinary pool, whose pictures get no pixel storage. */
	pool = media_picture_pool_create(width, height, free_max);
	if (pool == NULL)
		return NULL;
	pool->gpu = 1;

	/* Succeeded: the pool gives pictures without pixels. */
	return pool;
}

/*
 * Obtain a picture without a fixed checked-out limit; slow consumers cannot exhaust a decoder's tiny ring.
 */
struct media_picture *
media_picture_pool_get(
	struct media_picture_pool *pool)
{
	struct media_picture *picture;
	size_t luma;
	size_t chroma;

	/* The decoder owns the pool while get is permitted; close ends that right. */
	media_os_mutex_lock(&pool->lock);
	if (pool->closed != 0) {
		media_os_mutex_unlock(&pool->lock);
		return NULL;
	}

	/* Check the idle cache before allocating fresh pixel storage. */
	picture = pool->idle;
	if (picture != NULL) {
		pool->idle = picture->next;
		pool->free_count--;
	} else {
		/* Fresh storage is checked out under the pool lock, keeping live accounting exact. */
		picture = calloc(1U, sizeof(*picture));
		if (picture == NULL) {
			media_os_mutex_unlock(&pool->lock);
			return NULL;
		}

		/* Compute both plane sizes from the pool's fixed even pitch; a GPU picture has none. */
		luma = (size_t)pool->pitch * pool->height;
		chroma = (size_t)pool->pitch * ((pool->height + 1U) / 2U);
		if (pool->gpu == 0) {
			picture->luma = malloc(luma + chroma);
			if (picture->luma == NULL) {
				free(picture);
				media_os_mutex_unlock(&pool->lock);
				return NULL;
			}

			/* The chroma plane follows the luma plane. */
			picture->chroma = picture->luma + luma;
		}

		/* Bind dimensions to the owning pool. */
		picture->pool = pool;
		picture->width = pool->width;
		picture->height = pool->height;
		picture->pitch = pool->pitch;
		pool->live++;
	}

	/* Reuse resets all per-picture metadata rather than retaining a previous stream's colour or aspect. */
	picture->next = NULL;
	picture->refs = 1U;
	picture->aspect_num = 1U;
	picture->aspect_den = 1U;
	picture->colour = MEDIA_COLOUR_601;
	picture->full_range = 0;
	media_os_mutex_unlock(&pool->lock);
	return picture;
}

/*
 * Retire idle storage now while allowing exported pictures to retain their pool after decoder close.
 */
void
media_picture_pool_close(
	struct media_picture_pool *pool)
{
	struct media_picture *picture;
	struct media_picture *next;
	unsigned live;

	/* A failed decoder open may have made no pool. */
	if (pool == NULL)
		return;
	media_os_mutex_lock(&pool->lock);
	pool->closed = 1;
	picture = pool->idle;
	pool->idle = NULL;
	pool->free_count = 0U;

	/* Checked-out storage retains live ownership and is unaffected by freeing the idle list. */
	while (picture != NULL) {
		next = picture->next;
		picture_release(picture);
		pool->live--;
		picture = next;
	}

	/* Snapshot remaining live storage before releasing the pool lock. */
	live = pool->live;
	media_os_mutex_unlock(&pool->lock);

	/* The last outstanding picture will destroy a pool that still has live storage. */
	if (live == 0U)
		picture_pool_destroy(pool);
	return;
}

/*
 * Retain one exported picture under the same lock protecting idle recycling.
 */
void
media_picture_ref(
	struct media_picture *picture)
{
	media_os_mutex_lock(&picture->pool->lock);
	picture->refs++;
	media_os_mutex_unlock(&picture->pool->lock);
	return;
}

/*
 * Return a picture to its bounded idle cache, or release the final closed-pool allocation.
 */
void
media_picture_unref(
	void *object)
{
	struct media_picture *picture;
	struct media_picture_pool *pool;
	struct media_gpu_slots *slots;
	unsigned slot;
	int destroy;

	/* Taking no picture creates no release obligation. */
	picture = object;
	if (picture == NULL)
		return;
	pool = picture->pool;
	destroy = 0;
	media_os_mutex_lock(&pool->lock);
	picture->refs--;
	if (picture->refs != 0U) {
		media_os_mutex_unlock(&pool->lock);
		return;
	}

	/* The last reference lets the GPU image the picture held go, after the pool's lock. */
	slots = picture->gpu;
	slot = picture->gpu_slot;
	picture->gpu = NULL;

	/* Cached idle storage remains live only while its decoder-owned pool is open. */
	if (pool->closed == 0 && pool->free_count < pool->free_max) {
		picture->next = pool->idle;
		pool->idle = picture;
		pool->free_count++;
	} else {
		picture_release(picture);
		pool->live--;
		if (pool->closed != 0 && pool->live == 0U)
			destroy = 1;
	}

	/* Release the pool lock before destroying its final allocation. */
	media_os_mutex_unlock(&pool->lock);

	/* The context may decode into the image again. */
	if (slots != NULL)
		gpu_slots_release(slots, slot);

	/* No decoder or picture can reach a closed pool after the last live allocation retires. */
	if (destroy != 0)
		picture_pool_destroy(pool);
	return;
}

/*
 * Report visible cropped dimensions rather than padded GPU decode extents.
 */
void
media_picture_size(
	const void *object,
	int *width,
	int *height)
{
	const struct media_picture *picture;

	/* The copied CPU picture remains valid independently of its hardware session. */
	picture = object;
	*width = (int)picture->width;
	*height = (int)picture->height;
	return;
}

/*
 * Report sample aspect without baking it into either the pixel data or scaler's dimensions.
 */
void
media_picture_aspect(
	const void *object,
	int *num,
	int *den)
{
	const struct media_picture *picture;

	/* Invalid absent metadata always has a square-pixel presentation default. */
	picture = object;
	*num = 1;
	*den = 1;
	if (
		picture->aspect_num == 0U ||
		picture->aspect_num > 2147483647U ||
		picture->aspect_den == 0U ||
		picture->aspect_den > 2147483647U)
		return;
	*num = (int)picture->aspect_num;
	*den = (int)picture->aspect_den;
	return;
}

/*
 * Creates the shared record of a decoding context's GPU images, with the context's reference.
 */
struct media_gpu_slots *
media_gpu_slots_create(
	unsigned count)
{
	struct media_gpu_slots *slots;
	unsigned index;
	int error;

	/* No more images than the record holds. */
	if (count == 0U || count > MEDIA_GPU_SLOTS)
		return NULL;

	/* The record, with no image held and no handle yet. */
	slots = calloc(1U, sizeof(*slots));
	if (slots == NULL)
		return NULL;
	error = media_os_mutex_init(&slots->lock);
	if (error != 0) {
		free(slots);
		return NULL;
	}

	/* The context's reference, and no handle yet. */
	slots->refs = 1U;
	slots->count = count;
	for (index = 0U; index < MEDIA_GPU_SLOTS; index++) {
		slots->fd[index] = -1;
		slots->scanout_fd[index] = -1;
	}

	/* Succeeded: the context fills the handles and holds the first reference. */
	return slots;
}

/*
 * Makes a picture hold one GPU image of a context: the image is not decoded
 * into again until the picture's last reference goes.
 */
void
media_gpu_slots_hold(
	struct media_picture *picture,
	struct media_gpu_slots *slots,
	unsigned slot,
	uint32_t x,
	uint32_t y)
{
	/* The image is held, and the record stays while the picture does. */
	media_os_mutex_lock(&slots->lock);

	slots->held |= 1U << slot;
	slots->refs++;

	media_os_mutex_unlock(&slots->lock);

	/* The picture names the image and its window's corner. */
	picture->gpu = slots;
	picture->gpu_slot = slot;
	picture->gpu_x = x;
	picture->gpu_y = y;
}

/*
 * Reports the GPU images pictures hold, as a mask.
 */
uint32_t
media_gpu_slots_held(
	struct media_gpu_slots *slots)
{
	uint32_t held;

	/* A context without GPU pictures holds none. */
	if (slots == NULL)
		return 0U;

	/* The mask, as the pictures leave it. */
	media_os_mutex_lock(&slots->lock);

	held = slots->held;

	media_os_mutex_unlock(&slots->lock);

	/* Succeeded: the held images. */
	return held;
}

/*
 * Drops a reference to the record; the last closes the images' handles.
 */
void
media_gpu_slots_unref(
	struct media_gpu_slots *slots)
{
	unsigned refs;
	unsigned index;

	/* No record, nothing to drop. */
	if (slots == NULL)
		return;

	/* One reference fewer. */
	media_os_mutex_lock(&slots->lock);

	slots->refs--;
	refs = slots->refs;

	media_os_mutex_unlock(&slots->lock);

	/* Others still use the record. */
	if (refs != 0U)
		return;

	/* The last one closes the handles and frees the record. */
	for (index = 0U; index < MEDIA_GPU_SLOTS; index++) {
		media_os_close_descriptor(slots->fd[index]);
		media_os_close_descriptor(slots->scanout_fd[index]);
	}

	/* The maker's images, which no picture holds any more. */
	if (slots->retire != NULL)
		slots->retire(slots->retire_context);

	/* The record itself. */
	media_os_mutex_destroy(&slots->lock);
	free(slots);
}

/*
 * Describes a picture the GPU holds for a program that imports its image.
 */
int
media_picture_gpu(
	const void *object,
	struct media_gpu_picture *gpu)
{
	const struct media_picture *picture;
	struct media_gpu_slots *slots;

	/* A picture in the CPU's memory has no image. */
	picture = object;
	slots = picture->gpu;
	if (slots == NULL)
		return ENOTSUP;

	/* The context's image, its memory and the picture's window. */
	memset(gpu, 0, sizeof(*gpu));
	gpu->identity = slots->identity;
	gpu->slot = picture->gpu_slot;
	gpu->fd = slots->fd[picture->gpu_slot];
	gpu->memory_bytes = slots->memory_bytes;
	gpu->memory_type = slots->memory_type;
	gpu->image_width = slots->image_width;
	gpu->image_height = slots->image_height;
	gpu->x = picture->gpu_x;
	gpu->y = picture->gpu_y;
	gpu->width = picture->width;
	gpu->height = picture->height;
	gpu->colour = picture->colour;
	gpu->full_range = picture->full_range;

	/* Succeeded: gpu describes the picture. */
	return 0;
}

/*
 * Describes scanout image capability fd and NV12 plane offsets/strides
 * for a picture held on the GPU.
 */
int
media_picture_gpu_scanout(
	const void *object,
	struct media_gpu_scanout *scanout)
{
	const struct media_picture *picture;
	struct media_gpu_slots *slots;

	picture = object;
	slots = picture->gpu;
	if (slots == NULL || slots->scanout_fd[picture->gpu_slot] < 0 || slots->y_stride == 0U)
		return ENOTSUP;

	memset(scanout, 0, sizeof(*scanout));
	scanout->scanout_fd = slots->scanout_fd[picture->gpu_slot];
	scanout->y_stride = slots->y_stride;
	scanout->uv_stride = slots->uv_stride;
	scanout->y_offset = slots->y_offset;
	scanout->uv_offset = slots->uv_offset;
	return 0;
}

/*
 * Gives the description the kernel recorded for a GPU picture's scanout
 * capability, unchanged: an importer compares what it is handed with the
 * kernel's record, so the picture's colour space and range go separately
 * (media_gpu_picture), until the export records them.
 */
int
media_picture_gpu_scanout_image(
	const void *object,
	struct gpu_image_descriptor *image)
{
	const struct media_picture *picture;
	struct media_gpu_slots *slots;

	/* Only a picture whose image has a scanout capability. */
	picture = object;
	slots = picture->gpu;
	if (slots == NULL || slots->scanout_fd[picture->gpu_slot] < 0)
		return ENOTSUP;

	/* Succeeded: the kernel's description, to hand on with the capability. */
	*image = slots->scanout_image[picture->gpu_slot];
	return 0;
}

/*
 * Convert colour and scale a retained linear picture into the caller's ARGB canvas.
 */
int
media_picture_scale(
	const void *object,
	void **state,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	const struct media_picture *picture;
	struct picture_scaler *scaler;
	uint32_t y0;
	uint32_t y1;
	uint32_t converted[2];
	const uint32_t *top_row;
	const uint32_t *bottom_row;
	unsigned fraction;
	int y;
	double coordinate;
	int error;

	/* Validate destination shape before allocating a scaler or addressing source rows. */
	if (
		object == NULL ||
		state == NULL ||
		pixels == NULL)
		return EINVAL;
	if (width <= 0 || width > 8192)
		return EINVAL;
	if (height <= 0 || height > 8192)
		return EINVAL;
	if (stride < (size_t)width * sizeof(uint32_t))
		return EINVAL;
	picture = object;
	if (picture->colour > MEDIA_COLOUR_2020)
		return EINVAL;

	/* A picture the GPU holds has no pixels for the CPU to scale. */
	if (picture->luma == NULL)
		return ENOTSUP;
	error = media_os_once(&picture_once, picture_initialize);
	if (error != 0)
		return error;

	/* Equal-size pictures use the exact nearest chroma conversion without interpolation storage. */
	if ((uint32_t)width == picture->width && (uint32_t)height == picture->height) {
		/* Converts each row straight into the caller's row. */
		for (y = 0; y < height; y++) {
			picture_convert_row(picture, (uint32_t)y, pixels);
			pixels = (uint32_t *)((uint8_t *)pixels + stride);
		}

		/* Return success after the same-size conversion filled every output row. */
		return 0;
	}

	/* The scaler owns its mapping and scratch rows, surviving any decoder or picture change. */
	scaler = *state;
	if (scaler == NULL) {
		scaler = calloc(1U, sizeof(*scaler));
		if (scaler == NULL)
			return ENOMEM;
		*state = scaler;
	}

	/* Prepare reusable horizontal mapping for the requested scaled width. */
	error = picture_scaler_prepare(scaler, picture->width, width);
	if (error != 0)
		return error;

	/* The row each cache slot holds, of this picture; no row has the number of the height, so both are empty. */
	converted[0] = picture->height;
	converted[1] = picture->height;

	/* Centered bilinear mapping clamps the image's edges instead of accessing padding. */
	for (y = 0; y < height; y++) {
		coordinate = ((double)y + 0.5) * picture->height / height - 0.5;
		if (coordinate < 0.0)
			coordinate = 0.0;
		if (coordinate > picture->height - 1U)
			coordinate = picture->height - 1U;
		y0 = (uint32_t)coordinate;
		y1 = y0 + 1U;
		if (y1 == picture->height)
			y1 = y0;
		fraction = (unsigned)((coordinate - y0) * 65536.0 + 0.5);

		/* Convert the two source rows, unless the destination rows before already did. */
		top_row = picture_scaler_row(scaler, picture, y0, converted);
		bottom_row = picture_scaler_row(scaler, picture, y1, converted);

		/* Interpolate already converted colour with bounded integer weights. */
		picture_blend_row(top_row,
				  bottom_row,
				  scaler->indices,
				  scaler->fractions,
				  fraction,
				  (uint32_t)width,
				  pixels);

		/* Advance the destination using its caller-supplied byte stride. */
		pixels = (uint32_t *)((uint8_t *)pixels + stride);
	}

	/* Return success after every scaled output row has been written. */
	return 0;
}

/*
 * Release only scaler-owned scratch; no picture or Vulkan object is retained by this operation.
 */
void
media_picture_scaler_free(
	void *state)
{
	struct picture_scaler *scaler;

	/* The equal-size fast path may never have allocated a scaler. */
	scaler = state;
	if (scaler == NULL)
		return;
	free(scaler->indices);
	free(scaler->fractions);
	free(scaler->rows);
	free(scaler);
	return;
}

/* Generate integer BT.601/709/2020 contributions from their published luma coefficients. */
static void
picture_initialize(
	void)
{
	double kr;
	double kb;
	double kg;
	double yscale;
	double cscale;
	double offset;
	double chroma;
	unsigned colour;
	unsigned full;
	unsigned value;

	/* Every table entry is evaluated once rather than using per-pixel floating-point matrix arithmetic. */
	for (colour = 0U; colour < 3U; colour++) {
		kr = 0.299;
		kb = 0.114;
		if (colour == MEDIA_COLOUR_709) {
			kr = 0.2126;
			kb = 0.0722;
		} else if (colour == MEDIA_COLOUR_2020) {
			kr = 0.2627;
			kb = 0.0593;
		}

		/* Derive the green coefficient from the selected standard matrix. */
		kg = 1.0 - kr - kb;

		/* Limited-range luma/chroma use their different normative digital excursions. */
		for (full = 0U; full < 2U; full++) {
			yscale = 255.0 / 219.0;
			cscale = 255.0 / 224.0;
			offset = 16.0;
			if (full != 0U) {
				yscale = 1.0;
				cscale = 1.0;
				offset = 0.0;
			}

#ifdef MEDIA_PICTURE_NEON
			/* The factors of this matrix and range, which give exactly the entries below. */
			picture_factors[colour][full].luma_offset = (int32_t)offset;
			picture_factor(&picture_factors[colour][full], 0U, yscale * 65536.0);
			picture_factor(&picture_factors[colour][full], 1U, 2.0 * (1.0 - kr) * cscale * 65536.0);
			picture_factor(&picture_factors[colour][full], 2U, 2.0 * kb * (1.0 - kb) / kg * cscale * 65536.0);
			picture_factor(&picture_factors[colour][full], 3U, 2.0 * kr * (1.0 - kr) / kg * cscale * 65536.0);
			picture_factor(&picture_factors[colour][full], 4U, 2.0 * (1.0 - kb) * cscale * 65536.0);
#endif

			/* Signed chroma contributions fit comfortably in 32-bit fixed-point arithmetic. */
			for (value = 0U; value < 256U; value++) {
				chroma = ((double)value - 128.0) * cscale * 65536.0;
				picture_colours[colour][full][0][value] = (int32_t)(((double)value - offset) * yscale * 65536.0);
				picture_colours[colour][full][1][value] = (int32_t)(2.0 * (1.0 - kr) * chroma);
				picture_colours[colour][full][2][value] = (int32_t)(-2.0 * kb * (1.0 - kb) / kg * chroma);
				picture_colours[colour][full][3][value] = (int32_t)(-2.0 * kr * (1.0 - kr) / kg * chroma);
				picture_colours[colour][full][4][value] = (int32_t)(2.0 * (1.0 - kb) * chroma);
			}
		}
	}

	/* Finish publishing all immutable colour contribution tables. */
	return;
}

#ifdef MEDIA_PICTURE_NEON
/*
 * Sets one factor of the NEON conversion from a coefficient in 16.16 units:
 * the coefficient times 65536, rounded up, split into its whole and fraction
 * parts.  Rounding up makes the truncated products equal the table entries
 * for every sample.
 */
static void
picture_factor(
	struct media_picture_factors *factors,
	unsigned index,
	double coefficient)
{
	double scaled;
	uint64_t factor;

	/* The factor in units of 2 to the minus 16 of a 16.16 unit, rounded up. */
	scaled = coefficient * 65536.0;
	factor = (uint64_t)scaled;
	if ((double)factor < scaled)
		factor++;

	/* Its whole and fraction parts. */
	factors->whole[index] = (int32_t)(factor >> 16);
	factors->fraction[index] = (int32_t)(factor & 0xffffU);
}
#endif

/* Release an individual CPU allocation; callers maintain the corresponding pool's live accounting. */
static void
picture_release(
	struct media_picture *picture)
{
	/* A picture the GPU holds names its image's mapping, which is not its own. */
	if (picture->pool->gpu == 0)
		free(picture->luma);
	free(picture);
	return;
}

/* Lets a freed picture's GPU image be decoded into again, and drops its reference to the record. */
static void
gpu_slots_release(
	struct media_gpu_slots *slots,
	unsigned slot)
{
	/* The image is free. */
	media_os_mutex_lock(&slots->lock);

	slots->held &= ~(1U << slot);

	media_os_mutex_unlock(&slots->lock);

	/* The picture's reference goes. */
	media_gpu_slots_unref(slots);
}

/* Destroy a pool only when its decoder is closed and its final live picture has retired. */
static void
picture_pool_destroy(
	struct media_picture_pool *pool)
{
	media_os_mutex_destroy(&pool->lock);
	free(pool);
	return;
}

/* Converts one row of the picture at its own width into opaque canvas pixels, each chroma pair shared by two of them. */
static void
picture_convert_row(
	const struct media_picture *picture,
	uint32_t y,
	uint32_t *pixels)
{
	int32_t(*table)[256];
	const uint8_t *luma_row;
	const uint8_t *chroma_row;
	uint32_t pair_end;
	uint32_t x;
	unsigned full;
	unsigned u;
	unsigned v;
	int32_t red_part;
	int32_t green_part;
	int32_t blue_part;
	int32_t luma_left;
	int32_t luma_right;

	/* The row's samples and the tables of its colour space and range. */
	full = 0U;
	if (picture->full_range != 0)
		full = 1U;
	table = picture_colours[picture->colour][full];
	luma_row = picture->luma + (size_t)y * picture->pitch;
	chroma_row = picture->chroma + (size_t)(y / 2U) * picture->pitch;

	/* The pixels NEON converts first, where the build has it. */
	x = 0U;
#ifdef MEDIA_PICTURE_NEON
	x = media_picture_neon_convert_row(&picture_factors[picture->colour][full], luma_row, chroma_row, picture->width, pixels);
#endif

	/* Converts the rest two pixels at a time, which share one chroma pair. */
	pair_end = picture->width & ~1U;
	for (; x < pair_end; x += 2U) {
		u = chroma_row[x];
		v = chroma_row[x + 1U];
		red_part = table[1][v];
		green_part = table[2][u] + table[3][v];
		blue_part = table[4][u];
		luma_left = table[0][luma_row[x]];
		luma_right = table[0][luma_row[x + 1U]];

		pixels[x] = 0xff000000U |
		    (picture_clamp(luma_left + red_part) << 16U) |
		    (picture_clamp(luma_left + green_part) << 8U) |
		    picture_clamp(luma_left + blue_part);
		pixels[x + 1U] = 0xff000000U |
		    (picture_clamp(luma_right + red_part) << 16U) |
		    (picture_clamp(luma_right + green_part) << 8U) |
		    picture_clamp(luma_right + blue_part);
	}

	/* The last pixel of an odd width has a chroma pair to itself. */
	if (pair_end < picture->width)
		pixels[pair_end] = picture_pixel(picture, pair_end, y);
}

/* Interpolates two converted rows horizontally at the mapped positions, then vertically by one fraction. */
static void
picture_blend_row(
	const uint32_t *top_row,
	const uint32_t *bottom_row,
	const unsigned *indices,
	const unsigned *fractions,
	unsigned fraction,
	uint32_t width,
	uint32_t *pixels)
{
	uint32_t top;
	uint32_t bottom;
	uint32_t x;

	/* The pixels NEON makes first, where the build has it. */
	x = 0U;
#ifdef MEDIA_PICTURE_NEON
	x = media_picture_neon_blend_row(top_row, bottom_row, indices, fractions, fraction, width, pixels);
#endif

	/* Makes each remaining destination pixel from its two source columns in both rows. */
	for (; x < width; x++) {
		top = picture_blend(top_row[indices[x * 2U]], top_row[indices[x * 2U + 1U]], fractions[x]);
		bottom = picture_blend(bottom_row[indices[x * 2U]], bottom_row[indices[x * 2U + 1U]], fractions[x]);
		pixels[x] = picture_blend(top, bottom, fraction);
	}
}

/* Convert one visible NV12 sample, using its interleaved 4:2:0 chroma pair. */
static uint32_t
picture_pixel(
	const struct media_picture *picture,
	uint32_t x,
	uint32_t y)
{
	int32_t(*table)[256];
	int32_t luma;
	unsigned u;
	unsigned v;
	unsigned red;
	unsigned green;
	unsigned blue;

	/* The source pitch includes odd-width chroma padding but visible pixels never expose it. */
	table = picture_colours[picture->colour][0];
	if (picture->full_range != 0)
		table = picture_colours[picture->colour][1];
	luma = table[0][picture->luma[(size_t)y * picture->pitch + x]];
	u = picture->chroma[(size_t)(y / 2U) * picture->pitch + (x & ~1U)];
	v = picture->chroma[(size_t)(y / 2U) * picture->pitch + (x & ~1U) + 1U];
	red = picture_clamp(luma + table[1][v]);
	green = picture_clamp(luma + table[2][u] + table[3][v]);
	blue = picture_clamp(luma + table[4][u]);
	return 0xff000000U | (red << 16U) | (green << 8U) | blue;
}

/* Round and clamp a signed fixed-point digital colour channel. */
static unsigned
picture_clamp(
	int32_t value)
{
	/* Negative and over-range colour conversion results saturate before any unsigned shift. */
	if (value <= 0)
		return 0U;
	if (value >= 255 * 65536)
		return 255U;
	return (unsigned)(value + 32768) >> 16U;
}

/* Interpolate two opaque canvas pixels with one exact fixed-point weight. */
static uint32_t
picture_blend(
	uint32_t a,
	uint32_t b,
	unsigned fraction)
{
	uint32_t result;
	unsigned shift;
	unsigned channel;

	/* Independent byte accumulation avoids carries between adjacent colour channels. */
	result = 0xff000000U;
	for (shift = 0U; shift < 24U; shift += 8U) {
		channel = (((a >> shift) & 255U) * (65536U - fraction) + ((b >> shift) & 255U) * fraction + 32768U) >> 16U;
		result |= channel << shift;
	}

	/* Return the packed opaque ARGB pixel assembled from its clamped channels. */
	return result;
}

/* Rebuild horizontal maps transactionally when destination size or source geometry changes. */
static int
picture_scaler_prepare(
	struct picture_scaler *scaler,
	uint32_t source_width,
	int width)
{
	unsigned *indices;
	unsigned *fractions;
	uint32_t *rows;
	unsigned x0;
	unsigned x1;
	int x;
	double coordinate;

	/* A fixed geometry reuses all mapping and row storage across successive pictures. */
	if (scaler->width == width && scaler->source_width == source_width)
		return 0;
	/* Allocate horizontal source indices before their fractional weights. */
	indices = malloc((size_t)width * 2U * sizeof(*indices));
	if (indices == NULL)
		return ENOMEM;

	/* Allocate interpolation weights without changing the old scaler on failure. */
	fractions = malloc((size_t)width * sizeof(*fractions));
	if (fractions == NULL) {
		free(indices);
		return ENOMEM;
	}

	/* Allocate both conversion rows only after the new mapping arrays exist. */
	rows = malloc((size_t)source_width * 2U * sizeof(*rows));
	if (rows == NULL) {
		free(indices);
		free(fractions);
		return ENOMEM;
	}

	/* Evaluate pixel-center mapping once, clamping either source edge. */
	for (x = 0; x < width; x++) {
		coordinate = ((double)x + 0.5) * source_width / width - 0.5;
		if (coordinate < 0.0)
			coordinate = 0.0;
		if (coordinate > source_width - 1U)
			coordinate = source_width - 1U;
		x0 = (unsigned)coordinate;
		x1 = x0 + 1U;
		if (x1 == source_width)
			x1 = x0;
		indices[x * 2U] = x0;
		indices[x * 2U + 1U] = x1;
		fractions[x] = (unsigned)((coordinate - x0) * 65536.0 + 0.5);
	}

	/* Replace scaler mapping only after all three new allocations succeeded. */
	free(scaler->indices);
	free(scaler->fractions);
	free(scaler->rows);
	scaler->indices = indices;
	scaler->fractions = fractions;
	scaler->rows = rows;
	scaler->source_width = source_width;
	scaler->width = width;
	return 0;
}

/*
 * Gives one source row converted to canvas pixels, from the cache slot of its
 * parity; converted names the row each slot holds.  Two neighbouring rows are
 * therefore held at once, and the lower of them stays for the next
 * destination rows.
 */
static const uint32_t *
picture_scaler_row(
	struct picture_scaler *scaler,
	const struct media_picture *picture,
	uint32_t y,
	uint32_t converted[2])
{
	uint32_t *row;
	unsigned slot;

	/* The slot and its storage. */
	slot = y & 1U;
	row = scaler->rows + (size_t)slot * picture->width;

	/* Converts the row unless the slot already holds it. */
	if (converted[slot] != y) {
		picture_convert_row(picture, y, row);
		converted[slot] = y;
	}

	/* Succeeded: the converted row. */
	return row;
}
