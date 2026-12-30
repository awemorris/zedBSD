/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GPU's drawing of the records of canvases (canvas-gpu.h).
 *
 * A canvas's picture is an entry of the textures' table with a target of its
 * own.  A frame takes it (canvas_target_take), which says from which run it
 * has to be drawn, and stages the runs of all the frame's jobs together
 * (canvas_jobs_stage): a quad makes one instance, a mask is copied into the
 * masks' place (a kept glyph only once, found again by its serial), a
 * picture into the pictures' place, a gradient's ramp into a row of its last
 * ones (once a frame).  canvas_targets_record records a pass for
 * each job, before the page's own pass samples the pictures.
 *
 * Colors are premultiplied on the way, rounded as the CPU rounds the coverage
 * into the alpha, so that the two pictures differ only by the GPU's 8-bit
 * blending.
 */

#include "paint/canvas-gpu.h"
#include "paint/layer.h"
#include "paint/shaders.h"
#include "paint/texture.h"

#include "base/stats.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/*
 * The floats of the gradient's and of the sampled picture's fragment shaders'
 * words, which follow the vertex shader's 16 bytes; their layout takes the
 * more.
 */
#define CANVAS_FILL_WORDS	16U
#define CANVAS_TEXTURE_WORDS	20U

/* The shader's kinds of gradient (canvas-gradient.frag). */
#define CANVAS_FILL_LINEAR	0.0f
#define CANVAS_FILL_CONIC	1.0f
#define CANVAS_FILL_RADIAL	2.0f
#define CANVAS_FILL_NONE	3.0f

/* The corners of the unit square, before the instances in the buffer. */
#define CANVAS_CORNERS		6U
#define CANVAS_CORNER_BYTES	(CANVAS_CORNERS * 4U * sizeof(float))

/* The instances the buffer has room for at least. */
#define CANVAS_INSTANCES_MIN	4096U

/* The slots of the table of glyphs placed to begin with (a power of two). */
#define CANVAS_GLYPHS_MIN	1024U

/* What staging a job, or a part of it, came to. */
#define CANVAS_STAGED		0
#define CANVAS_GLYPHS_FULL	1
#define CANVAS_RESIDENTS_FULL	3
#define CANVAS_REFUSED		2

/* The PCI vendors whose GPUs draw the canvases of a page without being asked to (BROWSER_CANVAS). */
#define CANVAS_VENDOR_INTEL	0x8086U
#define CANVAS_VENDOR_NVIDIA	0x10deU
#define CANVAS_VENDOR_AMD	0x1002U

/*
 * Where one mask of the batch being staged was placed: whether it has a
 * place, and where.
 */
/* The pixels of one axis of a placed picture that are read in one way: an edge pixel at one point, or whole ones. */
struct canvas_span {
	int from;
	int to;
	double cover;
	double center;
	int edge;
};

struct canvas_place {
	int placed;
	uint32_t x;
	uint32_t y;
};

/*
 * The corners of the unit square (the last two components unused), read per
 * vertex, while the quads are read per instance.
 */
static const float canvas_corners[CANVAS_CORNERS][4] = {
	{0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f},
	{1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}
};

static struct paint_canvases *canvas_pool_open(struct paint_gpu *gpu);
static VkResult canvas_pool_objects(struct paint_gpu *gpu, struct paint_canvases *canvases);
static int canvas_pool_supported(const struct paint_gpu *gpu, struct paint_canvases *canvases);
static int canvas_store_fits(VkPhysicalDevice physical, VkFormat format, uint32_t width, uint32_t height);
static VkResult canvas_pass_make(struct paint_gpu *gpu, VkAttachmentLoadOp load, VkImageLayout initial, VkRenderPass *pass);
static VkResult canvas_pipelines_make(struct paint_gpu *gpu, struct paint_canvases *canvases);
static VkResult canvas_pipeline_make(struct paint_gpu *gpu, struct paint_canvases *canvases, int index);
static void canvas_pipeline_blend(int index, VkPipelineColorBlendAttachmentState *attachment);
static int canvas_pipeline_picture(int pipeline);
static void canvas_refuse(const struct canvas_frame *frame);
static int canvas_find(struct paint_gpu *gpu, uint64_t lineage, size_t *index);
static int canvas_oldest(const struct paint_gpu *gpu, uint64_t before, size_t *index);
static int canvas_target_make(struct paint_gpu *gpu, struct paint_canvases *canvases, uint32_t width, uint32_t height, size_t *index);
static VkResult canvas_target_create(struct paint_gpu *gpu, struct paint_canvases *canvases, uint32_t width, uint32_t height, struct paint_gpu_texture *texture);
static uint32_t canvas_round(uint32_t value);
static void canvas_entry_reset(struct paint_gpu *gpu, size_t index);
static void canvas_job_drop(struct paint_gpu *gpu, struct paint_canvases *canvases, size_t index);
static int canvas_job_stage(struct paint_gpu *gpu, struct paint_canvases *canvases, struct paint_canvas_job *job);
static void canvas_job_area(const struct paint_canvas_job *job, uint32_t width, uint32_t height, int *area);
static int canvas_job_runs(struct paint_gpu *gpu, struct paint_canvases *canvases, struct paint_canvas_job *job);
static int canvas_run_stage(struct paint_gpu *gpu, struct paint_canvases *canvases, struct paint_canvas_job *job, const struct canvas_run *run, const struct canvas_batch *batch, struct canvas_place *places);
static int canvas_quad_pipeline(const struct canvas_run *run, const struct canvas_quad *quad);
static void canvas_quad_color(int pipeline, const struct canvas_quad *quad, float *color);
static int canvas_mask_place(struct paint_canvases *canvases, const struct canvas_mask *mask, struct canvas_place *place);
static int canvas_picture_place(struct paint_gpu *gpu, struct paint_canvases *canvases, const struct img_bitmap *picture, uint32_t *x, uint32_t *y);
static int canvas_placed_stage(struct paint_gpu *gpu, struct paint_canvases *canvases, struct paint_canvas_job *job, const struct canvas_run *run);
static int canvas_resident_place(struct paint_gpu *gpu, struct paint_canvases *canvases, const struct img_bitmap *picture, const int part[4], uint32_t *x, uint32_t *y);
static int canvas_axis_spans(double low, double high, int first, int last, struct canvas_span *spans);
static int canvas_instance_add(struct paint_canvases *canvases, struct paint_canvas_job *job, int pipeline, const struct canvas_fill *fill, uint32_t row, const struct paint_canvas_instance *instance);
static int canvas_pictures_ready(struct paint_gpu *gpu, struct paint_canvases *canvases);
static int canvas_ramp_place(struct paint_gpu *gpu, struct paint_canvases *canvases, const struct canvas_ramp *ramp, uint32_t *row);
static void canvas_fill_words(const struct canvas_fill *fill, uint32_t row, float *words);
static void canvas_texture_words(const struct canvas_fill *fill, uint32_t row, float *words);
static void canvas_shelf_reset(struct paint_canvas_shelf *shelf);
static int canvas_shelf_take(struct paint_canvas_shelf *shelf, uint32_t width, uint32_t height, uint32_t *x, uint32_t *y);
static size_t canvas_glyphs_hash(uint64_t serial, size_t capacity);
static int canvas_glyphs_find(const struct paint_canvases *canvases, uint64_t serial, uint32_t *x, uint32_t *y);
static int canvas_glyphs_add(struct paint_canvases *canvases, uint64_t serial, uint32_t x, uint32_t y);
static void canvas_glyphs_insert(struct paint_canvas_glyph *table, size_t capacity, const struct paint_canvas_glyph *glyph);
static int canvas_glyphs_rebuild(struct paint_canvases *canvases, size_t capacity, size_t keep);
static void canvas_glyphs_empty(struct paint_canvases *canvases);
static int canvas_masks_ready(struct paint_gpu *gpu, struct paint_canvases *canvases);
static VkResult canvas_store_create(struct paint_gpu *gpu, struct paint_canvases *canvases, struct paint_canvas_store *store, VkFormat format, uint32_t width, uint32_t height);
static void canvas_store_release(struct paint_gpu *gpu, struct paint_canvases *canvases, struct paint_canvas_store *store);
static int canvas_instances_upload(struct paint_gpu *gpu, struct paint_canvases *canvases);
static VkResult canvas_instances_make(struct paint_gpu *gpu, struct paint_canvases *canvases, size_t capacity);
static void canvas_instances_free(struct paint_gpu *gpu, struct paint_canvases *canvases);
static void canvas_store_barrier(VkCommandBuffer commands, struct paint_canvas_store *store);
static void canvas_job_record(struct paint_gpu *gpu, struct paint_canvases *canvases, VkCommandBuffer commands, struct paint_canvas_job *job);

/*
 * Tells the longest side at which the canvases of a page may record their
 * drawing on a device: PAINT_GPU_TEXTURE_EDGE where it blends into and
 * samples the pictures, samples the places the masks and pictures are read
 * from, takes a picture that large as a target, and is a machine whose GPU
 * draws canvases without being asked to (forced: whatever machine it is);
 * 0 where the canvases are drawn into pixels.
 */
unsigned
paint_gpu_canvas_edge(
	VkPhysicalDevice physical,
	int forced)
{
	VkPhysicalDeviceProperties device;
	VkFormatProperties format;
	VkFormatFeatureFlags wanted;
	int fits;

	/* A picture is blended into and sampled. */
	vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_B8G8R8A8_UNORM, &format);
	wanted = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
	if ((format.optimalTilingFeatures & wanted) != wanted)
		return 0U;

	/* The places of the masks and of the pictures are linear images the host writes and the shaders sample. */
	fits = canvas_store_fits(physical, VK_FORMAT_R8_UNORM, PAINT_GPU_CANVAS_MASKS_WIDTH, PAINT_GPU_CANVAS_MASKS_HEIGHT);
	if (!fits)
		return 0U;
	fits = canvas_store_fits(physical, VK_FORMAT_B8G8R8A8_UNORM, PAINT_GPU_CANVAS_SHEET_SIDE, PAINT_GPU_CANVAS_SHEET_SIDE);
	if (!fits)
		return 0U;

	/* A picture as long as the longest side that records is a target. */
	vkGetPhysicalDeviceProperties(physical, &device);
	if (device.limits.maxImageDimension2D < PAINT_GPU_TEXTURE_EDGE ||
	    device.limits.maxFramebufferWidth < PAINT_GPU_TEXTURE_EDGE ||
	    device.limits.maxFramebufferHeight < PAINT_GPU_TEXTURE_EDGE)
		return 0U;

	/*
	 * Without being asked to, only the machines whose drawing was looked at: the GPUs of Intel, NVIDIA and AMD, and
	 * a device on the CPU (llvmpipe, which the tests use).  Other GPUs load a picture and draw a part of it, and
	 * sample linear R8, in ways nobody has checked on them.
	 */
	if (!forced &&
	    device.vendorID != CANVAS_VENDOR_INTEL &&
	    device.vendorID != CANVAS_VENDOR_NVIDIA &&
	    device.vendorID != CANVAS_VENDOR_AMD &&
	    device.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU)
		return 0U;

	/* Succeeded: the canvases record. */
	return PAINT_GPU_TEXTURE_EDGE;
}

/*
 * Destroys everything made for the canvases' pictures, once the device has
 * finished with it (the textures' pool may be closed before or after).
 */
void
canvas_pool_close(
	struct paint_gpu *gpu)
{
	struct paint_canvases *canvases;
	struct paint_gpu_texture *texture;
	size_t index;

	/* No canvas was met. */
	canvases = gpu->canvases;
	if (canvases == NULL)
		return;

	/* The pictures still in the textures' table. */
	for (index = 0; gpu->textures != NULL && index < gpu->textures->table.count; index++) {
		texture = wb_vector_at(&gpu->textures->table, index);
		if (texture->canvas != NULL)
			texture_drop(gpu, index);
	}

	/* The places the shaders read and the instances' buffer. */
	canvas_store_release(gpu, canvases, &canvases->masks);
	canvas_store_release(gpu, canvases, &canvases->pictures);
	canvas_store_release(gpu, canvases, &canvases->residents);
	canvas_keys_release(&canvases->resident_keys);
	canvas_instances_free(gpu, canvases);

	/* The pipelines, then what they were made from. */
	for (index = 0; index < CANVAS_PIPELINES; index++) {
		if (canvases->pipelines[index] != VK_NULL_HANDLE)
			vkDestroyPipeline(gpu->device, canvases->pipelines[index], NULL);
	}
	if (canvases->layout != VK_NULL_HANDLE)
		vkDestroyPipelineLayout(gpu->device, canvases->layout, NULL);
	if (canvases->gradient_layout != VK_NULL_HANDLE)
		vkDestroyPipelineLayout(gpu->device, canvases->gradient_layout, NULL);
	if (canvases->pass_clear != VK_NULL_HANDLE)
		vkDestroyRenderPass(gpu->device, canvases->pass_clear, NULL);
	if (canvases->pass_load != VK_NULL_HANDLE)
		vkDestroyRenderPass(gpu->device, canvases->pass_load, NULL);
	if (canvases->sampler != VK_NULL_HANDLE)
		vkDestroySampler(gpu->device, canvases->sampler, NULL);
	if (canvases->pool != VK_NULL_HANDLE)
		vkDestroyDescriptorPool(gpu->device, canvases->pool, NULL);

	/* The host's tables. */
	wb_vector_release(&canvases->staged);
	wb_vector_release(&canvases->draws);
	wb_vector_release(&canvases->jobs);
	free(canvases->table);
	free(canvases);
	gpu->canvases = NULL;
}

/*
 * Starts the next frame's staging, after the last frame's fence: a job the
 * last frame did not report is taken to have failed, the bands every frame
 * fills anew are emptied, pictures over the limits go (but not those the last
 * frame drew), and the places and the buffers are given back when no picture
 * is left.
 */
void
canvas_frame_begin(
	struct paint_gpu *gpu)
{
	struct paint_canvases *canvases;
	size_t victim;
	int found;

	/* No canvas was met, or none can be drawn. */
	canvases = gpu->canvases;
	if (canvases == NULL || canvases->disabled)
		return;

	/* A job nobody reported drew nothing that can be relied on. */
	canvas_frame_done(gpu, 0);
	canvas_shelf_reset(&canvases->tiles);
	canvas_shelf_reset(&canvases->sheet);
	canvases->ramp_count = 0U;

	/* Over a limit: the pictures used longest ago go, but not the ones the last frame drew. */
	while (gpu->frame > 0U && (canvases->count > canvases->count_max || canvases->bytes > canvases->bytes_max)) {
		found = canvas_oldest(gpu, gpu->frame - 1U, &victim);
		if (!found)
			break;
		texture_drop(gpu, victim);
	}

	/* No picture left: the places, the instances' buffer and the frame's tables go too. */
	if (canvases->count == 0U) {
		canvas_store_release(gpu, canvases, &canvases->masks);
		canvas_store_release(gpu, canvases, &canvases->pictures);
		canvas_store_release(gpu, canvases, &canvases->residents);
		canvas_keys_release(&canvases->resident_keys);
		canvas_shelf_reset(&canvases->resident_shelf);
		canvas_instances_free(gpu, canvases);
		wb_vector_release(&canvases->staged);
		wb_vector_release(&canvases->draws);
		wb_vector_release(&canvases->jobs);
		free(canvases->table);
		canvases->table = NULL;
		canvases->table_capacity = 0U;
		canvases->table_count = 0U;
	}
	wb_stats_set(WB_STAT_GPU_CANVASES_COUNT, (int64_t)canvases->count);
}

/*
 * Takes the picture of a canvas's frame for the frame being staged: 1 when
 * the image is drawn from the texture at *index (with the job that brings it
 * up to date, when it needs one), 0 when the CPU's pixels are to be drawn.
 * A picture holds one image per frame; a canvas that cannot have one is
 * refused.
 */
int
canvas_target_take(
	struct paint_gpu *gpu,
	const struct img_bitmap *image,
	size_t *index)
{
	const struct canvas_frame *frame;
	struct paint_canvases *canvases;
	struct paint_gpu_texture *texture;
	struct paint_canvas_target *target;
	struct paint_canvas_job job;
	size_t slot;
	size_t victim;
	size_t need;
	uint64_t first;
	uint32_t width;
	uint32_t height;
	int refused;
	int found;
	int made;
	int clear;
	int wanted;
	int error;

	/* Only a canvas's record is drawn here, and one refused before is not tried again. */
	frame = image->drawn;
	if (frame == NULL)
		return 0;
	refused = canvas_frame_refused(frame);
	if (refused)
		return 0;

	/* Without the textures' table there is no place for a picture: the canvas is told to keep to its pixels. */
	if (gpu->textures == NULL) {
		canvas_refuse(frame);
		return 0;
	}

	/* The pool is made with the first canvas; when it cannot be, canvases are drawn by the CPU. */
	canvases = gpu->canvases;
	if (canvases == NULL) {
		canvases = canvas_pool_open(gpu);
		if (canvases == NULL || canvases->disabled) {
			canvas_refuse(frame);
			return 0;
		}
	}
	if (canvases->disabled) {
		canvas_refuse(frame);
		return 0;
	}

	/* The picture's size, which the device may not take. */
	width = canvas_round((uint32_t)image->width);
	height = canvas_round((uint32_t)image->height);
	if (width > canvases->edge || height > canvases->edge) {
		canvas_refuse(frame);
		return 0;
	}

	/* The picture the canvas has: one per canvas, whatever serial it now shows. */
	found = canvas_find(gpu, image->lineage, &slot);
	if (found) {
		texture = wb_vector_at(&gpu->textures->table, slot);
		target = texture->canvas;

		/* One that this frame already draws, or has drawn, takes only the same picture again. */
		if (target->pending || texture->used == gpu->frame) {
			if (texture->serial != image->serial)
				return 0;
			*index = slot;
			return 1;
		}

		/* One of another size is made anew, unless the frame has drawn it. */
		if (texture->width != width || texture->height != height) {
			if (texture->used >= gpu->frame)
				return 0;
			texture_drop(gpu, slot);
			found = 0;
		}
	}

	/* No picture to use: room is made by the oldest ones the frame does not draw, and a new one is made. */
	if (!found) {
		need = (size_t)width * (size_t)height * 4U;
		while (canvases->count >= canvases->count_max || canvases->bytes + need > canvases->bytes_max) {
			wanted = canvas_oldest(gpu, gpu->frame, &victim);
			if (!wanted)
				break;
			texture_drop(gpu, victim);
		}
		if (canvases->count >= canvases->count_max || canvases->bytes + need > 2U * canvases->bytes_max) {
			canvas_refuse(frame);
			return 0;
		}
		made = canvas_target_make(gpu, canvases, width, height, &slot);
		if (!made) {
			canvas_refuse(frame);
			return 0;
		}
	}
	texture = wb_vector_at(&gpu->textures->table, slot);
	target = texture->canvas;

	/* What has to be drawn: the runs after what the picture holds, or all of them over the ground. */
	if (target->valid && frame->cleared <= target->end && target->end <= frame->end) {
		clear = 0;
		first = target->end;
		wanted = target->end != frame->end;
	} else {
		clear = 1;
		first = frame->cleared;
		wanted = 1;
	}

	/* The entry holds this image now, and the frame draws it. */
	texture->serial = image->serial;
	texture->lineage = image->lineage;
	texture->changed_since = image->changed_since;
	memcpy(texture->changed, image->changed, sizeof(texture->changed));
	texture->used = gpu->frame;
	texture->stamp = wb_stats_now_us();

	/* The job, when the picture is not up to date. */
	if (wanted) {
		memset(&job, 0, sizeof(job));
		job.texture = slot;
		job.frame = frame;
		job.first = first;
		job.clear = clear;
		error = wb_vector_push(&canvases->jobs, &job);
		if (error != 0) {
			canvas_refuse(frame);
			canvas_entry_reset(gpu, slot);
			return 0;
		}
		target->pending = 1;
		target->pending_end = frame->end;
	}

	/* Succeeded: the image is drawn from the texture. */
	*index = slot;
	return 1;
}

/*
 * Stages every job's runs: the masks and pictures into their places, the
 * instances into the draws and then into the buffer.  A canvas that does not
 * fit is refused and its job dropped.  Returns how many were refused; only
 * when it is 0 may the targets be recorded.
 */
int
canvas_jobs_stage(
	struct paint_gpu *gpu)
{
	struct paint_canvases *canvases;
	struct paint_canvas_job *job;
	size_t index;
	int restarted;
	int emptied;
	int again;
	int refused;
	int state;
	int ready;
	int sent;

	/* Nothing to stage. */
	canvases = gpu->canvases;
	if (canvases == NULL || canvases->disabled)
		return 0;
	wb_vector_clear(&canvases->staged);
	wb_vector_clear(&canvases->draws);
	if (canvases->jobs.count == 0U)
		return 0;
	refused = 0;

	/* The masks' place is needed by every job (even a pictures' one, for the quads without a mask). */
	ready = canvas_masks_ready(gpu, canvases);
	if (!ready) {
		while (canvases->jobs.count > 0U) {
			canvas_job_drop(gpu, canvases, canvases->jobs.count - 1U);
			refused++;
		}
		return refused;
	}

	/* Every job; a full glyph band, or a full place of the placed pictures, is emptied and the jobs are staged again, once each. */
	restarted = 0;
	emptied = 0;
	do {
		again = 0;
		wb_vector_clear(&canvases->staged);
		wb_vector_clear(&canvases->draws);
		canvas_shelf_reset(&canvases->tiles);
		canvas_shelf_reset(&canvases->sheet);
		canvases->ramp_count = 0U;
		index = 0;
		while (index < canvases->jobs.count) {
			job = wb_vector_at(&canvases->jobs, index);
			state = canvas_job_stage(gpu, canvases, job);
			if (state == CANVAS_STAGED) {
				index++;
				continue;
			}
			if (state == CANVAS_GLYPHS_FULL && !restarted) {
				canvas_glyphs_empty(canvases);
				restarted = 1;
				again = 1;
				break;
			}
			if (state == CANVAS_RESIDENTS_FULL && !emptied) {
				canvas_keys_empty(&canvases->resident_keys);
				canvas_shelf_reset(&canvases->resident_shelf);
				emptied = 1;
				again = 1;
				break;
			}
			canvas_job_drop(gpu, canvases, index);
			refused++;
		}
	} while (again);

	/* The instances into the buffer, when every job fits. */
	if (refused == 0) {
		sent = canvas_instances_upload(gpu, canvases);
		if (!sent) {
			while (canvases->jobs.count > 0U) {
				canvas_job_drop(gpu, canvases, canvases->jobs.count - 1U);
				refused++;
			}
		}
	}

	/* The quads are counted for a frame that keeps them; one that refused is staged again. */
	if (refused == 0)
		wb_stats_add(WB_STAT_GPU_CANVAS_QUADS_COUNT, (int64_t)canvases->staged.count);
	return refused;
}

/*
 * Gives back the frame's jobs before the page is staged again: their pictures
 * keep what they hold, nothing was drawn, and they may be taken again in the
 * same frame.
 */
void
canvas_frame_reset(
	struct paint_gpu *gpu)
{
	struct paint_canvases *canvases;
	const struct paint_canvas_job *job;
	size_t index;

	/* No canvas was met. */
	canvases = gpu->canvases;
	if (canvases == NULL || canvases->disabled)
		return;

	/* Each job's picture, then the frame's staging. */
	for (index = 0; index < canvases->jobs.count; index++) {
		job = wb_vector_at(&canvases->jobs, index);
		canvas_entry_reset(gpu, job->texture);
	}
	wb_vector_clear(&canvases->jobs);
	wb_vector_clear(&canvases->draws);
	wb_vector_clear(&canvases->staged);
}

/*
 * Records a pass for each job not recorded yet, after the barriers of the
 * places the host wrote: the runs drawn into the pictures, which the page's
 * pass samples later in the same submission.
 */
void
canvas_targets_record(
	struct paint_gpu *gpu,
	VkCommandBuffer commands)
{
	struct paint_canvases *canvases;
	struct paint_canvas_job *job;
	size_t index;

	/* No canvas was met. */
	canvases = gpu->canvases;
	if (canvases == NULL || canvases->disabled)
		return;

	/* The host's writes to the places before the shaders read them. */
	canvas_store_barrier(commands, &canvases->masks);
	canvas_store_barrier(commands, &canvases->pictures);
	canvas_store_barrier(commands, &canvases->residents);

	/* A job recorded before in this frame is not drawn twice. */
	for (index = 0; index < canvases->jobs.count; index++) {
		job = wb_vector_at(&canvases->jobs, index);
		if (!job->recorded)
			canvas_job_record(gpu, canvases, commands, job);
	}
}

/*
 * Tells how the frame ended: submitted (1), each job's picture holds the runs
 * up to the job's end; otherwise it holds nothing that can be relied on, and
 * the next frame draws it whole.
 */
void
canvas_frame_done(
	struct paint_gpu *gpu,
	int submitted)
{
	struct paint_canvases *canvases;
	const struct paint_canvas_job *job;
	struct paint_gpu_texture *texture;
	struct paint_canvas_target *target;
	size_t index;

	/* No canvas was met. */
	canvases = gpu->canvases;
	if (canvases == NULL || canvases->disabled)
		return;

	/* Each job's picture. */
	for (index = 0; index < canvases->jobs.count; index++) {
		job = wb_vector_at(&canvases->jobs, index);
		texture = wb_vector_at(&gpu->textures->table, job->texture);
		target = texture->canvas;
		if (target == NULL)
			continue;
		target->pending = 0;
		if (submitted > 0 && job->recorded) {
			target->end = target->pending_end;
			target->valid = 1;
		} else {
			target->valid = 0;
			texture->serial = 0U;
		}
	}
	wb_vector_clear(&canvases->jobs);
	wb_vector_clear(&canvases->draws);
	wb_vector_clear(&canvases->staged);
}

/* Collects the places still in the layout they were made in, at most room of them, and returns how many. */
size_t
canvas_fresh(
	const struct paint_gpu *gpu,
	VkImage *images,
	size_t room)
{
	const struct paint_canvases *canvases;
	size_t count;

	/* No canvas was met. */
	canvases = gpu->canvases;
	if (canvases == NULL)
		return 0;

	/* The masks' place, then the pictures' and the placed pictures'. */
	count = 0;
	if (canvases->masks.fresh && count < room) {
		images[count] = canvases->masks.image;
		count++;
	}
	if (canvases->pictures.fresh && count < room) {
		images[count] = canvases->pictures.image;
		count++;
	}
	if (canvases->residents.fresh && count < room) {
		images[count] = canvases->residents.image;
		count++;
	}
	return count;
}

/* Tells that the places left the layout they were made in (the images canvas_fresh listed were moved). */
void
canvas_settled(
	struct paint_gpu *gpu)
{
	struct paint_canvases *canvases;

	/* No canvas was met. */
	canvases = gpu->canvases;
	if (canvases == NULL)
		return;

	/* Every place. */
	canvases->masks.fresh = 0;
	canvases->pictures.fresh = 0;
	canvases->residents.fresh = 0;
}

/*
 * Gives back what a canvas's picture holds beside the texture's own objects
 * (its framebuffer, its set from the canvases' pool and its count), which the
 * textures' pool then destroys.
 */
void
canvas_target_release(
	struct paint_gpu *gpu,
	struct paint_gpu_texture *texture)
{
	struct paint_canvases *canvases;
	struct paint_canvas_target *target;

	/* An entry that is not a canvas's. */
	target = texture->canvas;
	if (target == NULL)
		return;
	canvases = gpu->canvases;

	/* The framebuffer and the set, which the pool that made the set takes back. */
	if (canvases != NULL) {
		if (target->framebuffer != VK_NULL_HANDLE)
			vkDestroyFramebuffer(gpu->device, target->framebuffer, NULL);
		if (texture->set != VK_NULL_HANDLE) {
			(void)vkFreeDescriptorSets(gpu->device, canvases->pool, 1U, &texture->set);
			texture->set = VK_NULL_HANDLE;
		}

		/* A picture that was made whole was counted. */
		if (texture->live) {
			canvases->count--;
			canvases->bytes -= texture->memory_bytes;
			wb_stats_set(WB_STAT_GPU_CANVASES_COUNT, (int64_t)canvases->count);
		}
	}
	free(target);
	texture->canvas = NULL;
}

/*
 * Makes the pool of the canvases' pictures for a renderer.  NULL when there
 * is no memory for it; a pool whose objects could not be made is returned
 * switched off.
 */
static struct paint_canvases *
canvas_pool_open(
	struct paint_gpu *gpu)
{
	struct paint_canvases *canvases;
	int supported;
	VkResult error;

	/* The pool's own tables. */
	canvases = calloc(1U, sizeof(*canvases));
	if (canvases == NULL)
		return NULL;
	wb_vector_init(&canvases->staged, sizeof(struct paint_canvas_instance));
	wb_vector_init(&canvases->draws, sizeof(struct paint_canvas_draw));
	wb_vector_init(&canvases->jobs, sizeof(struct paint_canvas_job));
	canvases->count_max = PAINT_GPU_CANVASES_MAX;
	canvases->bytes_max = PAINT_GPU_CANVAS_BUDGET;
	gpu->canvases = canvases;

	/* The bands of the places. */
	canvases->glyphs.top = 0U;
	canvases->glyphs.bottom = PAINT_GPU_CANVAS_GLYPHS_HEIGHT;
	canvases->glyphs.width = PAINT_GPU_CANVAS_MASKS_WIDTH;
	canvases->tiles.top = PAINT_GPU_CANVAS_GLYPHS_HEIGHT;
	canvases->tiles.bottom = PAINT_GPU_CANVAS_MASKS_HEIGHT;
	canvases->tiles.width = PAINT_GPU_CANVAS_MASKS_WIDTH;
	canvases->sheet.top = 0U;
	canvases->sheet.bottom = PAINT_GPU_CANVAS_SHEET_SIDE - PAINT_GPU_CANVAS_RAMPS;
	canvases->sheet.width = PAINT_GPU_CANVAS_SHEET_SIDE;
	canvases->resident_shelf.top = 0U;
	canvases->resident_shelf.bottom = PAINT_GPU_CANVAS_RESIDENT_SIDE;
	canvases->resident_shelf.width = PAINT_GPU_CANVAS_RESIDENT_SIDE;

	/* The formats the device must take, then the objects. */
	supported = canvas_pool_supported(gpu, canvases);
	if (!supported) {
		canvases->disabled = 1;
		return canvases;
	}
	error = canvas_pool_objects(gpu, canvases);
	if (error != VK_SUCCESS)
		canvases->disabled = 1;
	return canvases;
}

/* Tells whether the device draws into the pictures and samples the places, and notes the largest side of a picture. */
static int
canvas_pool_supported(
	const struct paint_gpu *gpu,
	struct paint_canvases *canvases)
{
	VkFormatProperties format;
	VkImageFormatProperties properties;
	VkFormatFeatureFlags wanted;
	uint32_t edge;
	VkResult error;

	/* A picture is blended into and sampled. */
	vkGetPhysicalDeviceFormatProperties(gpu->physical, VK_FORMAT_B8G8R8A8_UNORM, &format);
	wanted = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
	if ((format.optimalTilingFeatures & wanted) != wanted)
		return 0;
	if ((format.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0U)
		return 0;

	/* The masks' place is sampled while the host writes it. */
	vkGetPhysicalDeviceFormatProperties(gpu->physical, VK_FORMAT_R8_UNORM, &format);
	if ((format.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0U)
		return 0;

	/* The largest side of a picture. */
	memset(&properties, 0, sizeof(properties));
	error = vkGetPhysicalDeviceImageFormatProperties(gpu->physical, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0U, &properties);
	if (error != VK_SUCCESS)
		return 0;
	edge = properties.maxExtent.width;
	if (properties.maxExtent.height < edge)
		edge = properties.maxExtent.height;
	if (edge > PAINT_GPU_TEXTURE_EDGE)
		edge = PAINT_GPU_TEXTURE_EDGE;
	edge -= edge % PAINT_GPU_CANVAS_STEP;
	canvases->edge = edge;

	/* Succeeded: the device draws canvases. */
	return 1;
}

/* Tells whether a device takes a linear image of a format and size the shaders sample. */
static int
canvas_store_fits(
	VkPhysicalDevice physical,
	VkFormat format,
	uint32_t width,
	uint32_t height)
{
	VkImageFormatProperties properties;
	VkResult error;

	/* A combination the device does not take, or one whose images are smaller, does not fit. */
	memset(&properties, 0, sizeof(properties));
	error = vkGetPhysicalDeviceImageFormatProperties(physical, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_SAMPLED_BIT, 0U, &properties);
	if (error != VK_SUCCESS)
		return 0;
	if (properties.maxExtent.width < width || properties.maxExtent.height < height)
		return 0;

	/* Succeeded: it fits. */
	return 1;
}

/* Makes the passes, the sampler, the descriptor pool and the pipelines. */
static VkResult
canvas_pool_objects(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases)
{
	VkSamplerCreateInfo sampler;
	VkDescriptorPoolSize pool_size;
	VkDescriptorPoolCreateInfo pool;
	VkResult error;

	/* The pass that clears a picture and the one that draws over what it holds. */
	error = canvas_pass_make(gpu, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_IMAGE_LAYOUT_UNDEFINED, &canvases->pass_clear);
	if (error != VK_SUCCESS)
		return error;
	error = canvas_pass_make(gpu, VK_ATTACHMENT_LOAD_OP_LOAD, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, &canvases->pass_load);
	if (error != VK_SUCCESS)
		return error;

	/* The places are read at the texels' centres. */
	memset(&sampler, 0, sizeof(sampler));
	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.magFilter = VK_FILTER_NEAREST;
	sampler.minFilter = VK_FILTER_NEAREST;
	sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	gpu->operation = "vkCreateSampler";
	error = vkCreateSampler(gpu->device, &sampler, NULL, &canvases->sampler);
	if (error != VK_SUCCESS)
		return error;

	/* A set for each picture and for the three places. */
	memset(&pool_size, 0, sizeof(pool_size));
	pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	pool_size.descriptorCount = PAINT_GPU_CANVASES_MAX + 3U;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	pool.maxSets = PAINT_GPU_CANVASES_MAX + 3U;
	pool.poolSizeCount = 1U;
	pool.pPoolSizes = &pool_size;
	gpu->operation = "vkCreateDescriptorPool";
	error = vkCreateDescriptorPool(gpu->device, &pool, NULL, &canvases->pool);
	if (error != VK_SUCCESS)
		return error;

	/* The pipelines. */
	error = canvas_pipelines_make(gpu, canvases);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: canvases can be drawn. */
	return VK_SUCCESS;
}

/* Makes a pass of one color attachment that is kept and left readable by a shader. */
static VkResult
canvas_pass_make(
	struct paint_gpu *gpu,
	VkAttachmentLoadOp load,
	VkImageLayout initial,
	VkRenderPass *pass)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependencies[2];
	VkRenderPassCreateInfo create;
	VkResult error;

	/* The picture. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.format = VK_FORMAT_B8G8R8A8_UNORM;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = load;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = initial;
	attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	/* The one subpass, with the dependencies the renderer's passes have. */
	reference.attachment = 0U;
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;
	paint_gpu_dependencies(dependencies);

	/* The pass. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	create.attachmentCount = 1U;
	create.pAttachments = &attachment;
	create.subpassCount = 1U;
	create.pSubpasses = &subpass;
	create.dependencyCount = 2U;
	create.pDependencies = dependencies;
	gpu->operation = "vkCreateRenderPass";
	error = vkCreateRenderPass(gpu->device, &create, NULL, pass);
	if (error != VK_SUCCESS) {
		*pass = VK_NULL_HANDLE;
		return error;
	}

	/* Succeeded: the pass. */
	return VK_SUCCESS;
}

/* Makes the canvas's pipeline layouts and the pipelines every canvas draws by. */
static VkResult
canvas_pipelines_make(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases)
{
	VkPushConstantRange push;
	VkPushConstantRange gradient_push[2];
	VkDescriptorSetLayout gradient_sets[2];
	VkPipelineLayoutCreateInfo layout;
	VkResult error;
	int index;

	/* The layout: one set (the renderer's, a sampled image) and the vertex shader's 16 bytes. */
	memset(&push, 0, sizeof(push));
	push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
	push.size = 4U * sizeof(float);
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount = 1U;
	layout.pSetLayouts = &gpu->set_layout;
	layout.pushConstantRangeCount = 1U;
	layout.pPushConstantRanges = &push;
	gpu->operation = "vkCreatePipelineLayout";
	error = vkCreatePipelineLayout(gpu->device, &layout, NULL, &canvases->layout);
	if (error != VK_SUCCESS)
		return error;

	/*
	 * The gradient's layout, the sampled picture's too: the masks' and the pictures' (or the placed pictures') sets, and
	 * the fragment shader's words after those 16 bytes.
	 */
	gradient_sets[0] = gpu->set_layout;
	gradient_sets[1] = gpu->set_layout;
	gradient_push[0] = push;
	memset(&gradient_push[1], 0, sizeof(gradient_push[1]));
	gradient_push[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	gradient_push[1].offset = 4U * (uint32_t)sizeof(float);
	gradient_push[1].size = CANVAS_TEXTURE_WORDS * (uint32_t)sizeof(float);
	layout.setLayoutCount = 2U;
	layout.pSetLayouts = gradient_sets;
	layout.pushConstantRangeCount = 2U;
	layout.pPushConstantRanges = gradient_push;
	gpu->operation = "vkCreatePipelineLayout";
	error = vkCreatePipelineLayout(gpu->device, &layout, NULL, &canvases->gradient_layout);
	if (error != VK_SUCCESS)
		return error;

	/* The pipelines every canvas may draw by; a mode's picture's are made when first drawn. */
	for (index = 0; index < CANVAS_PIPELINE_ATOP; index++) {
		error = canvas_pipeline_make(gpu, canvases, index);
		if (error != VK_SUCCESS)
			return error;
	}

	/* Succeeded: the pipelines. */
	return VK_SUCCESS;
}

/* Makes one of the canvas's pipelines from its two shaders. */
static VkResult
canvas_pipeline_make(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	int index)
{
	static const VkDynamicState dynamic[] = {
		VK_DYNAMIC_STATE_VIEWPORT,
		VK_DYNAMIC_STATE_SCISSOR
	};
	const uint32_t *vertex_code;
	const uint32_t *fragment_code;
	size_t vertex_size;
	size_t fragment_size;
	VkShaderModule modules[2];
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription bindings[2];
	VkVertexInputAttributeDescription attributes[5];
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineColorBlendAttachmentState attachment;
	VkPipelineColorBlendStateCreateInfo blend;
	VkPipelineDynamicStateCreateInfo dynamic_state;
	VkGraphicsPipelineCreateInfo pipeline;
	uint32_t location;
	uint32_t at;
	VkResult error;
	int picture;

	/* Two bindings: a vertex's corner and an instance's quad. */
	memset(bindings, 0, sizeof(bindings));
	bindings[0].binding = 0U;
	bindings[0].stride = 4U * (uint32_t)sizeof(float);
	bindings[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	bindings[1].binding = 1U;
	bindings[1].stride = (uint32_t)sizeof(struct paint_canvas_instance);
	bindings[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

	/* The corner at location 0, and the rectangle, texel, color and part at 1 to 4. */
	memset(attributes, 0, sizeof(attributes));
	attributes[0].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	for (location = 1U; location < 5U; location++) {
		attributes[location].location = location;
		attributes[location].binding = 1U;
		attributes[location].format = VK_FORMAT_R32G32B32A32_SFLOAT;
		attributes[location].offset = (location - 1U) * 4U * (uint32_t)sizeof(float);
	}
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 2U;
	input.pVertexBindingDescriptions = bindings;
	input.vertexAttributeDescriptionCount = 5U;
	input.pVertexAttributeDescriptions = attributes;
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

	/* The viewport and scissor follow each job, nothing is culled and nothing multisampled. */
	memset(&viewport, 0, sizeof(viewport));
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = 1U;
	viewport.scissorCount = 1U;
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1U;
	blend.pAttachments = &attachment;
	memset(&dynamic_state, 0, sizeof(dynamic_state));
	dynamic_state.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic_state.dynamicStateCount = 2U;
	dynamic_state.pDynamicStates = dynamic;

	/* The pipeline's shaders: the mask's, unless its kind has its own. */
	vertex_code = paint_canvas_vert;
	vertex_size = sizeof(paint_canvas_vert);
	fragment_code = paint_canvas_mask_frag;
	fragment_size = sizeof(paint_canvas_mask_frag);
	picture = canvas_pipeline_picture(index);
	if (picture) {
		fragment_code = paint_canvas_picture_frag;
		fragment_size = sizeof(paint_canvas_picture_frag);
	} else if (index == CANVAS_PIPELINE_FLAT) {
		fragment_code = paint_flat_frag;
		fragment_size = sizeof(paint_flat_frag);
	} else if (index == CANVAS_PIPELINE_GRADIENT) {
		vertex_code = paint_canvas_gradient_vert;
		vertex_size = sizeof(paint_canvas_gradient_vert);
		fragment_code = paint_canvas_gradient_frag;
		fragment_size = sizeof(paint_canvas_gradient_frag);
	} else if (index == CANVAS_PIPELINE_TEXTURE) {
		vertex_code = paint_canvas_gradient_vert;
		vertex_size = sizeof(paint_canvas_gradient_vert);
		fragment_code = paint_canvas_texture_frag;
		fragment_size = sizeof(paint_canvas_texture_frag);
	} else if (index == CANVAS_PIPELINE_IMAGE) {
		vertex_code = paint_canvas_image_vert;
		vertex_size = sizeof(paint_canvas_image_vert);
		fragment_code = paint_canvas_image_frag;
		fragment_size = sizeof(paint_canvas_image_frag);
	}

	/* The two modules. */
	memset(modules, 0, sizeof(modules));
	error = paint_gpu_module(gpu, vertex_code, vertex_size, &modules[0]);
	if (error == VK_SUCCESS)
		error = paint_gpu_module(gpu, fragment_code, fragment_size, &modules[1]);

	/* The stages, and the pipeline over them. */
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = modules[0];
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = modules[1];
	stages[1].pName = "main";
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	pipeline.stageCount = 2U;
	pipeline.pStages = stages;
	pipeline.pVertexInputState = &input;
	pipeline.pInputAssemblyState = &assembly;
	pipeline.pViewportState = &viewport;
	pipeline.pRasterizationState = &raster;
	pipeline.pMultisampleState = &multisample;
	pipeline.pColorBlendState = &blend;
	pipeline.pDynamicState = &dynamic_state;
	pipeline.renderPass = canvases->pass_clear;
	pipeline.layout = canvases->layout;
	if (index == CANVAS_PIPELINE_GRADIENT || index == CANVAS_PIPELINE_TEXTURE)
		pipeline.layout = canvases->gradient_layout;
	canvas_pipeline_blend(index, &attachment);
	if (error == VK_SUCCESS) {
		gpu->operation = "vkCreateGraphicsPipelines";
		error = vkCreateGraphicsPipelines(gpu->device, VK_NULL_HANDLE, 1U, &pipeline, NULL, &canvases->pipelines[index]);
		if (error != VK_SUCCESS)
			canvases->pipelines[index] = VK_NULL_HANDLE;
	}

	/* The modules are not needed once the pipeline is made. */
	for (at = 0; at < 2U; at++) {
		if (modules[at] != VK_NULL_HANDLE)
			vkDestroyShaderModule(gpu->device, modules[at], NULL);
	}
	if (error != VK_SUCCESS)
		return error;
	wb_stats_add(WB_STAT_GPU_PIPELINE_COUNT, 1);

	/* Succeeded: the pipeline. */
	return VK_SUCCESS;
}

/*
 * Gives a pipeline's blend: over (premultiplied), the clear taking away, the
 * flat one writing, and a mode's picture by the factors of its mode, the same
 * for the color and the alpha.
 */
static void
canvas_pipeline_blend(
	int index,
	VkPipelineColorBlendAttachmentState *attachment)
{
	VkBlendFactor source;
	VkBlendFactor destination;

	/* Over, unless the pipeline's kind says otherwise. */
	source = VK_BLEND_FACTOR_ONE;
	destination = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	switch (index) {
	case CANVAS_PIPELINE_CLEAR:
		source = VK_BLEND_FACTOR_ZERO;
		break;
	case CANVAS_PIPELINE_ATOP:
		source = VK_BLEND_FACTOR_DST_ALPHA;
		break;
	case CANVAS_PIPELINE_UNDER:
		source = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
		destination = VK_BLEND_FACTOR_ONE;
		break;
	case CANVAS_PIPELINE_OUT:
		source = VK_BLEND_FACTOR_ZERO;
		break;
	case CANVAS_PIPELINE_LIGHTER:
		destination = VK_BLEND_FACTOR_ONE;
		break;
	case CANVAS_PIPELINE_XOR:
		source = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
		break;
	default:
		break;
	}

	/* The flat one writes without blending. */
	memset(attachment, 0, sizeof(*attachment));
	attachment->colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
	    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	attachment->blendEnable = VK_TRUE;
	if (index == CANVAS_PIPELINE_FLAT)
		attachment->blendEnable = VK_FALSE;
	attachment->srcColorBlendFactor = source;
	attachment->srcAlphaBlendFactor = source;
	attachment->dstColorBlendFactor = destination;
	attachment->dstAlphaBlendFactor = destination;
	attachment->colorBlendOp = VK_BLEND_OP_ADD;
	attachment->alphaBlendOp = VK_BLEND_OP_ADD;
}

/* Tells whether a pipeline draws a picture's texels: over, or by a mode. */
static int
canvas_pipeline_picture(
	int pipeline)
{
	return pipeline == CANVAS_PIPELINE_PICTURE || pipeline >= CANVAS_PIPELINE_ATOP;
}

/* Refuses a canvas's frame: the canvas is drawn by the CPU, and keeps to its pixels. */
static void
canvas_refuse(
	const struct canvas_frame *frame)
{
	canvas_frame_refuse(frame);
	wb_stats_add(WB_STAT_GPU_CANVAS_REFUSED_COUNT, 1);
}

/*
 * Finds the picture of the canvas of a lineage: 1 with its place.  A texture
 * of the lineage that is not a canvas's picture (the canvas's pixels before
 * it kept a record) is destroyed when the frame does not draw it.
 */
static int
canvas_find(
	struct paint_gpu *gpu,
	uint64_t lineage,
	size_t *index)
{
	struct paint_gpu_texture *texture;
	size_t at;
	int found;

	/* No lineage is no canvas's. */
	if (lineage == 0U)
		return 0;

	/* Every entry of the lineage. */
	found = 0;
	for (at = 0; at < gpu->textures->table.count; at++) {
		texture = wb_vector_at(&gpu->textures->table, at);
		if (!texture->live || texture->lineage != lineage)
			continue;
		if (texture->canvas != NULL) {
			*index = at;
			found = 1;
		} else if (texture->used < gpu->frame) {
			texture_drop(gpu, at);
		}
	}
	return found;
}

/* Finds the canvas's picture used longest ago among those last drawn in a frame before the one given; 0 when there is none. */
static int
canvas_oldest(
	const struct paint_gpu *gpu,
	uint64_t before,
	size_t *index)
{
	const struct paint_gpu_texture *texture;
	const struct paint_gpu_texture *best;
	size_t at;

	/* Every live canvas's picture. */
	best = NULL;
	for (at = 0; at < gpu->textures->table.count; at++) {
		texture = wb_vector_at(&gpu->textures->table, at);
		if (!texture->live || texture->canvas == NULL || texture->used >= before)
			continue;
		if (best != NULL && texture->stamp >= best->stamp)
			continue;
		best = texture;
		*index = at;
	}
	return best != NULL;
}

/* Makes a picture of a size in a place of the textures' table; 0 when it cannot be made. */
static int
canvas_target_make(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	uint32_t width,
	uint32_t height,
	size_t *index)
{
	struct paint_gpu_texture *texture;
	struct paint_canvas_target *target;
	size_t slot;
	int placed;
	VkResult error;

	/* A place in the table. */
	placed = texture_place(gpu, &slot);
	if (!placed)
		return 0;

	/* The target that marks the entry as a canvas's. */
	target = calloc(1U, sizeof(*target));
	if (target == NULL)
		return 0;
	texture = wb_vector_at(&gpu->textures->table, slot);
	texture->canvas = target;

	/* Its objects; what was made goes with the place when one cannot be. */
	error = canvas_target_create(gpu, canvases, width, height, texture);
	if (error != VK_SUCCESS) {
		texture_drop(gpu, slot);
		return 0;
	}

	/* Succeeded: the picture holds nothing yet. */
	*index = slot;
	return 1;
}

/*
 * Makes the objects of a picture in an entry: the image in the device's own
 * memory, its view, the set the page samples it through and the framebuffer
 * the passes draw into.  When it fails what was made is left in the entry.
 */
static VkResult
canvas_target_create(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	uint32_t width,
	uint32_t height,
	struct paint_gpu_texture *texture)
{
	VkImageCreateInfo image;
	VkMemoryRequirements requirements;
	VkImageViewCreateInfo view;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorImageInfo image_info;
	VkWriteDescriptorSet write;
	VkFramebufferCreateInfo framebuffer;
	VkResult error;

	/* The image: drawn into, sampled by the page, and copied out of by a test or a check. */
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = VK_FORMAT_B8G8R8A8_UNORM;
	image.extent.width = width;
	image.extent.height = height;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_OPTIMAL;
	image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	gpu->operation = "vkCreateImage";
	error = vkCreateImage(gpu->device, &image, NULL, &texture->image);
	if (error != VK_SUCCESS) {
		texture->image = VK_NULL_HANDLE;
		return error;
	}

	/* Its memory, the device's own when there is such a type. */
	vkGetImageMemoryRequirements(gpu->device, texture->image, &requirements);
	error = paint_gpu_memory(gpu->physical, gpu->device, &requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &texture->memory, &gpu->operation);
	if (error == VK_ERROR_FEATURE_NOT_PRESENT)
		error = paint_gpu_memory(gpu->physical, gpu->device, &requirements, 0U, &texture->memory, &gpu->operation);
	if (error != VK_SUCCESS) {
		texture->memory = VK_NULL_HANDLE;
		return error;
	}
	texture->memory_bytes = (size_t)requirements.size;

	/* Binds the memory to the image. */
	gpu->operation = "vkBindImageMemory";
	error = vkBindImageMemory(gpu->device, texture->image, texture->memory, 0U);
	if (error != VK_SUCCESS)
		return error;

	/* The view the passes draw into and the shader samples. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = texture->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = VK_FORMAT_B8G8R8A8_UNORM;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	gpu->operation = "vkCreateImageView";
	error = vkCreateImageView(gpu->device, &view, NULL, &texture->view);
	if (error != VK_SUCCESS) {
		texture->view = VK_NULL_HANDLE;
		return error;
	}

	/* The set the page samples it through, with the page's sampler. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = canvases->pool;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &gpu->set_layout;
	gpu->operation = "vkAllocateDescriptorSets";
	error = vkAllocateDescriptorSets(gpu->device, &allocate, &texture->set);
	if (error != VK_SUCCESS) {
		texture->set = VK_NULL_HANDLE;
		return error;
	}
	memset(&image_info, 0, sizeof(image_info));
	image_info.sampler = gpu->sampler;
	image_info.imageView = texture->view;
	image_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = texture->set;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &image_info;
	vkUpdateDescriptorSets(gpu->device, 1U, &write, 0U, NULL);

	/* The framebuffer of both passes. */
	memset(&framebuffer, 0, sizeof(framebuffer));
	framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebuffer.renderPass = canvases->pass_clear;
	framebuffer.attachmentCount = 1U;
	framebuffer.pAttachments = &texture->view;
	framebuffer.width = width;
	framebuffer.height = height;
	framebuffer.layers = 1U;
	gpu->operation = "vkCreateFramebuffer";
	error = vkCreateFramebuffer(gpu->device, &framebuffer, NULL, &texture->canvas->framebuffer);
	if (error != VK_SUCCESS) {
		texture->canvas->framebuffer = VK_NULL_HANDLE;
		return error;
	}

	/* The picture counts against the canvases' budget. */
	texture->width = width;
	texture->height = height;
	texture->live = 1;
	canvases->count++;
	canvases->bytes += texture->memory_bytes;
	wb_stats_set(WB_STAT_GPU_CANVASES_COUNT, (int64_t)canvases->count);

	/* Succeeded: the picture's objects. */
	return VK_SUCCESS;
}

/* A side of a picture: the value rounded up to a multiple of PAINT_GPU_CANVAS_STEP. */
static uint32_t
canvas_round(
	uint32_t value)
{
	return (value + PAINT_GPU_CANVAS_STEP - 1U) / PAINT_GPU_CANVAS_STEP * PAINT_GPU_CANVAS_STEP;
}

/*
 * Forgets that a job was made for a picture: it holds what it held, it shows
 * no serial, and the frame may take it again.
 */
static void
canvas_entry_reset(
	struct paint_gpu *gpu,
	size_t index)
{
	struct paint_gpu_texture *texture;

	texture = wb_vector_at(&gpu->textures->table, index);
	texture->serial = 0U;
	texture->used = gpu->frame > 0U ? gpu->frame - 1U : 0U;
	if (texture->canvas != NULL)
		texture->canvas->pending = 0;
}

/* Refuses the canvas of a job, gives its picture back and takes the job out of the list. */
static void
canvas_job_drop(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	size_t index)
{
	struct paint_canvas_job *jobs;

	/* The canvas and its picture. */
	jobs = canvases->jobs.items;
	canvas_refuse(jobs[index].frame);
	canvas_entry_reset(gpu, jobs[index].texture);

	/* The jobs after it move down. */
	memmove(&jobs[index], &jobs[index + 1U], (canvases->jobs.count - index - 1U) * sizeof(*jobs));
	canvases->jobs.count--;
}

/*
 * Stages one job: its area and the instances of its runs.  When it does not
 * fit, what it placed and made is taken back.
 */
static int
canvas_job_stage(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	struct paint_canvas_job *job)
{
	const struct paint_gpu_texture *texture;
	struct paint_canvas_shelf glyphs;
	struct paint_canvas_shelf tiles;
	struct paint_canvas_shelf sheet;
	struct paint_canvas_shelf residents;
	size_t glyphs_count;
	size_t residents_count;
	size_t staged_count;
	size_t draws_count;
	size_t ramp_count;
	int state;
	int rebuilt;

	/* What to take back when it does not fit. */
	glyphs = canvases->glyphs;
	tiles = canvases->tiles;
	sheet = canvases->sheet;
	residents = canvases->resident_shelf;
	residents_count = canvases->resident_keys.count;
	glyphs_count = canvases->table_count;
	staged_count = canvases->staged.count;
	draws_count = canvases->draws.count;
	ramp_count = canvases->ramp_count;

	/* The area the pass draws in. */
	texture = wb_vector_at(&gpu->textures->table, job->texture);
	canvas_job_area(job, texture->width, texture->height, job->area);
	job->draw_first = draws_count;
	job->draw_count = 0;

	/* Its runs, one instance per quad. */
	state = canvas_job_runs(gpu, canvases, job);
	if (state == CANVAS_STAGED)
		return CANVAS_STAGED;

	/* Takes back the places, the glyphs added and the instances made. */
	canvases->glyphs = glyphs;
	canvases->tiles = tiles;
	canvases->sheet = sheet;
	canvases->resident_shelf = residents;
	canvases->ramp_count = ramp_count;

	/* The parts placed since then are forgotten; without memory for that, every one is (their places are not reused). */
	(void)canvas_keys_forget(&canvases->resident_keys, residents_count);

	/* The glyphs added since then are forgotten; without memory for that, every one is (their places are not reused). */
	rebuilt = canvas_glyphs_rebuild(canvases, canvases->table_capacity, glyphs_count);
	if (!rebuilt) {
		memset(canvases->table, 0, canvases->table_capacity * sizeof(*canvases->table));
		canvases->table_count = 0U;
	}
	canvases->staged.count = staged_count;
	canvases->draws.count = draws_count;
	return state;
}

/* The area a job draws in: the whole picture when it clears, otherwise the pixels its runs touch within the canvas. */
static void
canvas_job_area(
	const struct paint_canvas_job *job,
	uint32_t width,
	uint32_t height,
	int *area)
{
	const struct canvas_batch *batch;
	const struct canvas_run *run;
	uint64_t number;

	/* A clearing pass draws the ground too. */
	area[0] = 0;
	area[1] = 0;
	area[2] = (int)width;
	area[3] = (int)height;
	if (job->clear)
		return;

	/* The runs' bounds, joined. */
	area[0] = job->frame->width;
	area[1] = job->frame->height;
	area[2] = 0;
	area[3] = 0;
	for (number = job->first; number < job->frame->end; number++) {
		run = canvas_frame_run(job->frame, number, &batch);
		if (run == NULL)
			break;
		if (run->bounds[0] < area[0])
			area[0] = run->bounds[0];
		if (run->bounds[1] < area[1])
			area[1] = run->bounds[1];
		if (run->bounds[2] > area[2])
			area[2] = run->bounds[2];
		if (run->bounds[3] > area[3])
			area[3] = run->bounds[3];
	}

	/* Within the canvas, and never empty (a pass needs a render area). */
	if (area[0] < 0)
		area[0] = 0;
	if (area[1] < 0)
		area[1] = 0;
	if (area[2] > job->frame->width)
		area[2] = job->frame->width;
	if (area[3] > job->frame->height)
		area[3] = job->frame->height;
	if (area[2] <= area[0] || area[3] <= area[1]) {
		area[0] = 0;
		area[1] = 0;
		area[2] = 1;
		area[3] = 1;
	}
}

/* Stages the runs of a job from its first number to the frame's end, with the places of each batch's masks. */
static int
canvas_job_runs(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	struct paint_canvas_job *job)
{
	const struct canvas_batch *batch;
	const struct canvas_batch *held;
	const struct canvas_run *run;
	struct canvas_place *places;
	uint64_t number;
	int state;

	/* Each run; the places of a batch's masks are kept while its runs go on. */
	held = NULL;
	places = NULL;
	state = CANVAS_STAGED;
	for (number = job->first; state == CANVAS_STAGED && number < job->frame->end; number++) {
		run = canvas_frame_run(job->frame, number, &batch);
		if (run == NULL)
			break;
		if (batch != held) {
			free(places);
			places = calloc(batch->masks.count + 1U, sizeof(*places));
			held = batch;
			if (places == NULL) {
				state = CANVAS_REFUSED;
				break;
			}
		}
		state = canvas_run_stage(gpu, canvases, job, run, batch, places);
	}
	free(places);
	return state;
}

/* Stages one run: its picture or its gradient's ramp, then an instance for each quad with the mask it names placed. */
static int
canvas_run_stage(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	struct paint_canvas_job *job,
	const struct canvas_run *run,
	const struct canvas_batch *batch,
	struct canvas_place *places)
{
	const struct canvas_quad *quads;
	const struct canvas_quad *quad;
	struct canvas_mask *const *masks;
	struct paint_canvas_instance instance;
	struct canvas_place *place;
	uint32_t sheet_x;
	uint32_t sheet_y;
	uint32_t ramp_row;
	uint32_t part_x;
	uint32_t part_y;
	size_t index;
	int pipeline;
	int state;
	int added;
	int placed;
	int picture;
	VkResult error;

	/* A placed picture's parts are sampled from their place, split where its edges cover pixels in part. */
	if (run->placed) {
		state = canvas_placed_stage(gpu, canvases, job, run);
		return state;
	}

	/* A picture run's pixels go into the pictures' place once. */
	sheet_x = 0U;
	sheet_y = 0U;
	if (run->picture.hold != NULL) {
		placed = canvas_picture_place(gpu, canvases, &run->picture, &sheet_x, &sheet_y);
		if (!placed)
			return CANVAS_REFUSED;
	}

	/* A gradient's ramp goes into its row once. */
	ramp_row = 0U;
	if (run->fill != NULL && run->fill->ramp != NULL) {
		placed = canvas_ramp_place(gpu, canvases, run->fill->ramp, &ramp_row);
		if (!placed)
			return CANVAS_REFUSED;
	}

	/* A sampled picture's part goes into the placed pictures' place once; its draws carry where (16 bits each). */
	if (run->fill != NULL && run->fill->ramp == NULL) {
		state = canvas_resident_place(gpu, canvases, &run->fill->picture, run->fill->sampling.part, &part_x, &part_y);
		if (state != CANVAS_STAGED)
			return state;
		ramp_row = part_x + part_y * 65536U;
	}

	/* An instance for each quad. */
	quads = (const struct canvas_quad *)batch->quads.items + run->first;
	masks = batch->masks.items;
	for (index = 0; index < run->count; index++) {
		quad = &quads[index];
		pipeline = canvas_quad_pipeline(run, quad);
		if (canvases->pipelines[pipeline] == VK_NULL_HANDLE) {
			error = canvas_pipeline_make(gpu, canvases, pipeline);
			if (error != VK_SUCCESS)
				return CANVAS_REFUSED;
		}
		memset(&instance, 0, sizeof(instance));
		instance.rect[0] = (float)quad->left;
		instance.rect[1] = (float)quad->top;
		instance.rect[2] = (float)quad->right;
		instance.rect[3] = (float)quad->bottom;
		canvas_quad_color(pipeline, quad, instance.color);

		/* The texels: of the picture, of the mask, or the one texel of 1 at the glyphs' first place. */
		picture = canvas_pipeline_picture(pipeline);
		if (picture) {
			instance.texel[0] = (float)((int)sheet_x + quad->left - run->picture_x);
			instance.texel[1] = (float)((int)sheet_y + quad->top - run->picture_y);
			instance.texel[2] = 1.0f;
		} else if (quad->mask != 0U) {
			place = &places[quad->mask - 1U];
			if (!place->placed) {
				state = canvas_mask_place(canvases, masks[quad->mask - 1U], place);
				if (state != CANVAS_STAGED)
					return state;
			}
			instance.texel[0] = (float)((int)place->x + quad->mask_x);
			instance.texel[1] = (float)((int)place->y + quad->mask_y);
			instance.texel[2] = 1.0f;
		}

		added = canvas_instance_add(canvases, job, pipeline, run->fill, ramp_row, &instance);
		if (!added)
			return CANVAS_REFUSED;
	}

	/* Succeeded: the run is staged. */
	return CANVAS_STAGED;
}

/* The pipeline a quad is drawn by: a large opaque one without a mask needs no blending. */
static int
canvas_quad_pipeline(
	const struct canvas_run *run,
	const struct canvas_quad *quad)
{
	int64_t area;

	/* A gradient's run, a sampled picture's, a picture's (over or by its mode), or a clearing one. */
	if (run->fill != NULL && run->fill->ramp != NULL)
		return CANVAS_PIPELINE_GRADIENT;
	if (run->fill != NULL)
		return CANVAS_PIPELINE_TEXTURE;
	if (run->picture.hold != NULL) {
		switch (run->kind) {
		case CANVAS_RUN_ATOP:
			return CANVAS_PIPELINE_ATOP;
		case CANVAS_RUN_UNDER:
			return CANVAS_PIPELINE_UNDER;
		case CANVAS_RUN_OUT:
			return CANVAS_PIPELINE_OUT;
		case CANVAS_RUN_LIGHTER:
			return CANVAS_PIPELINE_LIGHTER;
		case CANVAS_RUN_XOR:
			return CANVAS_PIPELINE_XOR;
		default:
			return CANVAS_PIPELINE_PICTURE;
		}
	}
	if (run->kind == CANVAS_RUN_CLEAR)
		return CANVAS_PIPELINE_CLEAR;

	/* Otherwise painted over, unless it covers every pixel of it with an opaque color. */
	area = (int64_t)(quad->right - quad->left) * (int64_t)(quad->bottom - quad->top);
	if (quad->mask == 0U && quad->coverage == 255U && (quad->color >> 24) == 0xffU && area >= PAINT_GPU_CANVAS_FLAT_AREA)
		return CANVAS_PIPELINE_FLAT;
	return CANVAS_PIPELINE_MASK;
}

/*
 * The color of a quad's instance: premultiplied by the alpha the CPU would
 * paint it with (the coverage rounded into it as canvas_paint_pixel does), the
 * coverage alone for a clear, a picture, a gradient and a sampled picture, and
 * as it is for a flat one.
 */
static void
canvas_quad_color(
	int pipeline,
	const struct canvas_quad *quad,
	float *color)
{
	unsigned alpha;
	unsigned scaled;
	float part;
	int picture;

	/* A clear takes away by its coverage, a picture's texels, a gradient's and a sampled picture's are scaled by it. */
	picture = canvas_pipeline_picture(pipeline);
	if (picture ||
	    pipeline == CANVAS_PIPELINE_CLEAR ||
	    pipeline == CANVAS_PIPELINE_GRADIENT ||
	    pipeline == CANVAS_PIPELINE_TEXTURE) {
		color[0] = 0.0f;
		color[1] = 0.0f;
		color[2] = 0.0f;
		color[3] = (float)quad->coverage / 255.0f;
		return;
	}

	/* The alpha with the coverage in it. */
	alpha = (quad->color >> 24) & 0xffU;
	scaled = alpha;
	if (quad->coverage != 255U)
		scaled = (alpha * quad->coverage + 127U) / 255U;
	part = (float)scaled / 255.0f;
	color[0] = (float)((quad->color >> 16) & 0xffU) / 255.0f * part;
	color[1] = (float)((quad->color >> 8) & 0xffU) / 255.0f * part;
	color[2] = (float)(quad->color & 0xffU) / 255.0f * part;
	color[3] = part;
}

/*
 * Gives a mask a place in the masks' store: a kept one is found by its serial
 * or goes into the glyphs' band, another into the shapes' band of this frame.
 */
static int
canvas_mask_place(
	struct paint_canvases *canvases,
	const struct canvas_mask *mask,
	struct canvas_place *place)
{
	struct paint_canvas_store *store;
	uint32_t x;
	uint32_t y;
	size_t row;
	int found;
	int fits;
	int added;

	/* A glyph placed before stays where it is. */
	if (mask->kept) {
		found = canvas_glyphs_find(canvases, mask->serial, &place->x, &place->y);
		if (found) {
			place->placed = 1;
			return CANVAS_STAGED;
		}
		fits = canvas_shelf_take(&canvases->glyphs, (uint32_t)mask->width, (uint32_t)mask->height, &x, &y);
		if (!fits)
			return CANVAS_GLYPHS_FULL;
		added = canvas_glyphs_add(canvases, mask->serial, x, y);
		if (!added)
			return CANVAS_REFUSED;
	} else {
		fits = canvas_shelf_take(&canvases->tiles, (uint32_t)mask->width, (uint32_t)mask->height, &x, &y);
		if (!fits)
			return CANVAS_REFUSED;
	}

	/* The alphas, row by row. */
	store = &canvases->masks;
	for (row = 0; row < (size_t)mask->height; row++)
		memcpy(store->map + ((size_t)y + row) * store->pitch + x, mask->alpha + row * (size_t)mask->width, (size_t)mask->width);
	store->written = 1;
	wb_stats_add(WB_STAT_GPU_CANVAS_UPLOAD_BYTES, (int64_t)mask->width * (int64_t)mask->height);

	/* Succeeded: the mask has a place. */
	place->placed = 1;
	place->x = x;
	place->y = y;
	return CANVAS_STAGED;
}

/* Copies a picture's pixels, premultiplied, into the pictures' place, made with the first one; 0 when it does not fit. */
static int
canvas_picture_place(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	const struct img_bitmap *picture,
	uint32_t *x,
	uint32_t *y)
{
	struct paint_canvas_store *store;
	size_t row;
	int ready;
	int fits;

	/* The place the pictures go to. */
	ready = canvas_pictures_ready(gpu, canvases);
	if (!ready)
		return 0;
	store = &canvases->pictures;

	/* Room for the picture, then its rows. */
	fits = canvas_shelf_take(&canvases->sheet, (uint32_t)picture->width, (uint32_t)picture->height, x, y);
	if (!fits)
		return 0;
	for (row = 0; row < (size_t)picture->height; row++)
		paint_gpu_premultiply_row((uint32_t *)(void *)(store->map + ((size_t)*y + row) * store->pitch) + *x, picture->pixels + row * (size_t)picture->width, (size_t)picture->width);
	store->written = 1;
	wb_stats_add(WB_STAT_GPU_CANVAS_UPLOAD_BYTES, (int64_t)picture->width * (int64_t)picture->height * 4);

	/* Succeeded: the picture has a place. */
	return 1;
}

/*
 * Stages a run of a placed picture: its part of the picture in the store that
 * keeps it, then an instance for each rectangle of its pixels that reads and
 * is covered in one way (the columns and rows its edges cover in part apart
 * from the middle), with the coverage the CPU gives those pixels.
 */
static int
canvas_placed_stage(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	struct paint_canvas_job *job,
	const struct canvas_run *run)
{
	const struct canvas_placement *place;
	const struct canvas_span *column;
	const struct canvas_span *row;
	struct canvas_span columns[3];
	struct canvas_span rows[3];
	struct paint_canvas_instance instance;
	uint32_t x;
	uint32_t y;
	unsigned level;
	int column_count;
	int row_count;
	int across;
	int down;
	int state;
	int added;

	/* The picture's part. */
	state = canvas_resident_place(gpu, canvases, &run->picture, run->placement.source, &x, &y);
	if (state != CANVAS_STAGED)
		return state;

	/* The columns and rows read in one way. */
	place = &run->placement;
	column_count = canvas_axis_spans(place->dest[0], place->dest[2], place->area[0], place->area[2], columns);
	row_count = canvas_axis_spans(place->dest[1], place->dest[3], place->area[1], place->area[3], rows);
	for (down = 0; down < row_count; down++) {
		row = &rows[down];
		for (across = 0; across < column_count; across++) {
			column = &columns[across];
			level = (unsigned)(column->cover * row->cover * place->alpha * 255.0 + 0.5);
			if (level == 0U)
				continue;
			if (level > 255U)
				level = 255U;

			/* The point the left and top edges read, and the texels a pixel moves (none for an edge's one point). */
			memset(&instance, 0, sizeof(instance));
			instance.rect[0] = (float)column->from;
			instance.rect[1] = (float)row->from;
			instance.rect[2] = (float)column->to;
			instance.rect[3] = (float)row->to;
			if (column->edge) {
				instance.texel[0] = (float)(place->sx + (column->center - place->dx) / place->scale_x - (double)place->source[0] + (double)x);
			} else {
				instance.texel[0] = (float)(place->sx + ((double)column->from - place->dx) / place->scale_x - (double)place->source[0] + (double)x);
				instance.texel[2] = (float)(1.0 / place->scale_x);
			}
			if (row->edge) {
				instance.texel[1] = (float)(place->sy + (row->center - place->dy) / place->scale_y - (double)place->source[1] + (double)y);
			} else {
				instance.texel[1] = (float)(place->sy + ((double)row->from - place->dy) / place->scale_y - (double)place->source[1] + (double)y);
				instance.texel[3] = (float)(1.0 / place->scale_y);
			}
			instance.color[0] = place->smooth ? 1.0f : 0.0f;
			instance.color[3] = (float)level / 255.0f;
			instance.part[0] = (float)x;
			instance.part[1] = (float)y;
			instance.part[2] = (float)(x + (uint32_t)(place->source[2] - place->source[0]) - 1U);
			instance.part[3] = (float)(y + (uint32_t)(place->source[3] - place->source[1]) - 1U);
			added = canvas_instance_add(canvases, job, CANVAS_PIPELINE_IMAGE, NULL, 0U, &instance);
			if (!added)
				return CANVAS_REFUSED;
		}
	}

	/* Succeeded: the run is staged. */
	return CANVAS_STAGED;
}

/*
 * Gives where a part (left, top, right, bottom) of a picture a run samples is
 * in the placed pictures' place: found by its key, or copied there
 * premultiplied.
 */
static int
canvas_resident_place(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	const struct img_bitmap *picture,
	const int part[4],
	uint32_t *x,
	uint32_t *y)
{
	const struct canvas_key_slot *slot;
	struct paint_canvas_store *store;
	struct canvas_key key;
	size_t width;
	size_t height;
	size_t row;
	VkResult result;
	int fits;
	int error;

	/* A part placed before stays where it is. */
	memset(&key, 0, sizeof(key));
	key.serial = picture->serial;
	key.width = picture->width;
	key.height = picture->height;
	memcpy(key.part, part, sizeof(key.part));
	slot = canvas_keys_find(&canvases->resident_keys, &key);
	if (slot != NULL) {
		*x = slot->x;
		*y = slot->y;
		return CANVAS_STAGED;
	}

	/* The place, made with the first part. */
	store = &canvases->residents;
	if (store->image == VK_NULL_HANDLE) {
		result = canvas_store_create(gpu, canvases, store, VK_FORMAT_B8G8R8A8_UNORM, PAINT_GPU_CANVAS_RESIDENT_SIDE, PAINT_GPU_CANVAS_RESIDENT_SIDE);
		if (result != VK_SUCCESS)
			return CANVAS_REFUSED;
	}

	/* Room for it, and its key. */
	width = (size_t)(key.part[2] - key.part[0]);
	height = (size_t)(key.part[3] - key.part[1]);
	fits = canvas_shelf_take(&canvases->resident_shelf, (uint32_t)width, (uint32_t)height, x, y);
	if (!fits)
		return CANVAS_RESIDENTS_FULL;
	error = canvas_keys_add(&canvases->resident_keys, &key, *x, *y);
	if (error != 0)
		return CANVAS_REFUSED;

	/* Its rows. */
	for (row = 0; row < height; row++) {
		paint_gpu_premultiply_row((uint32_t *)(void *)(store->map + ((size_t)*y + row) * store->pitch) + *x,
		    picture->pixels + ((size_t)key.part[1] + row) * (size_t)picture->width + (size_t)key.part[0], width);
	}
	store->written = 1;
	wb_stats_add(WB_STAT_GPU_CANVAS_UPLOAD_BYTES, (int64_t)(width * height * 4U));

	/* Succeeded: the part has its place. */
	return CANVAS_STAGED;
}

/*
 * Splits the pixels first..last of one axis of a placed picture's rectangle
 * low..high into the spans read in one way: a first and a last pixel the
 * rectangle covers in part (each read at the middle of what it covers) and
 * the whole ones between.  Returns how many, at most 3.
 */
static int
canvas_axis_spans(
	double low,
	double high,
	int first,
	int last,
	struct canvas_span *spans)
{
	struct canvas_span span;
	int ends[2];
	double from;
	double to;
	int middle_from;
	int middle_to;
	int count;
	int index;
	int pixel;

	/* The first and the last pixel the rectangle reaches, and where the whole ones start and end. */
	ends[0] = (int)floor(low);
	ends[1] = (int)ceil(high) - 1;
	middle_from = ends[0];
	middle_to = ends[1] + 1;
	count = 0;
	for (index = 0; index < 2; index++) {
		pixel = ends[index];
		if (index == 1 && pixel == ends[0])
			break;
		from = low > (double)pixel ? low : (double)pixel;
		to = high < (double)pixel + 1.0 ? high : (double)pixel + 1.0;
		if (to - from >= 1.0)
			continue;
		if (index == 0)
			middle_from = pixel + 1;
		else
			middle_to = pixel;

		/* An edge pixel inside what is drawn. */
		if (pixel < first || pixel >= last || to <= from)
			continue;
		span.from = pixel;
		span.to = pixel + 1;
		span.cover = to - from;
		span.center = (from + to) / 2.0;
		span.edge = 1;
		spans[count] = span;
		count++;
	}

	/* The whole pixels between. */
	if (middle_from < first)
		middle_from = first;
	if (middle_to > last)
		middle_to = last;
	if (middle_to > middle_from) {
		span.from = middle_from;
		span.to = middle_to;
		span.cover = 1.0;
		span.center = 0.0;
		span.edge = 0;
		spans[count] = span;
		count++;
	}
	return count;
}

/* Makes the pictures' place when there is none; 0 when it cannot be made. */
static int
canvas_pictures_ready(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases)
{
	VkResult error;

	/* One made before. */
	if (canvases->pictures.image != VK_NULL_HANDLE)
		return 1;

	/* A new one. */
	error = canvas_store_create(gpu, canvases, &canvases->pictures, VK_FORMAT_B8G8R8A8_UNORM, PAINT_GPU_CANVAS_SHEET_SIDE, PAINT_GPU_CANVAS_SHEET_SIDE);
	if (error != VK_SUCCESS)
		return 0;
	return 1;
}

/*
 * Gives a gradient's ramp its row of the pictures' place, its texels (as
 * premultiplied as the pictures') copied there once a frame; 0 when the
 * ramps' rows are all taken or the place cannot be made.
 */
static int
canvas_ramp_place(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	const struct canvas_ramp *ramp,
	uint32_t *row)
{
	struct paint_canvas_store *store;
	uint32_t taken;
	size_t index;
	int ready;

	/* One this frame holds already. */
	for (index = 0; index < canvases->ramp_count; index++) {
		if (canvases->ramps[index] != ramp->serial)
			continue;
		*row = PAINT_GPU_CANVAS_SHEET_SIDE - PAINT_GPU_CANVAS_RAMPS + (uint32_t)index;
		return 1;
	}

	/* A row of its own, when one is left. */
	if (canvases->ramp_count >= PAINT_GPU_CANVAS_RAMPS || (uint32_t)ramp->width != PAINT_GPU_CANVAS_SHEET_SIDE)
		return 0;
	ready = canvas_pictures_ready(gpu, canvases);
	if (!ready)
		return 0;
	store = &canvases->pictures;
	taken = PAINT_GPU_CANVAS_SHEET_SIDE - PAINT_GPU_CANVAS_RAMPS + (uint32_t)canvases->ramp_count;
	memcpy(store->map + (size_t)taken * store->pitch, ramp->texels, (size_t)ramp->width * sizeof(*ramp->texels));
	store->written = 1;
	canvases->ramps[canvases->ramp_count] = ramp->serial;
	canvases->ramp_count++;
	wb_stats_add(WB_STAT_GPU_CANVAS_UPLOAD_BYTES, (int64_t)ramp->width * (int64_t)sizeof(*ramp->texels));

	/* Succeeded: the ramp has its row. */
	*row = taken;
	return 1;
}

/*
 * The gradient fragment shader's words for a fill whose ramp is in a row
 * (canvas-gradient.frag): the matrix into gradient space with the global
 * alpha and the row, then the kind's numbers.  A linear gradient's t is one
 * sum over the pixel's centre, and a radial one's cone is judged, here in
 * double precision, as paint/vector/vec-gradient.c judges it.
 */
static void
canvas_fill_words(
	const struct canvas_fill *fill,
	uint32_t row,
	float *words)
{
	const struct vec_gradient *gradient;
	const struct vec_matrix *matrix;
	double dx;
	double dy;
	double length_squared;
	double turns;
	double change;
	double scale;
	double a;

	/* The matrix, the alpha and the row's centre. */
	gradient = &fill->gradient;
	matrix = &gradient->to_gradient;
	words[0] = matrix->a;
	words[1] = matrix->c;
	words[2] = matrix->e;
	words[3] = (float)fill->alpha;
	words[4] = matrix->b;
	words[5] = matrix->d;
	words[6] = matrix->f;
	words[7] = ((float)row + 0.5f) / (float)PAINT_GPU_CANVAS_SHEET_SIDE;
	words[8] = 0.0f;
	words[9] = 0.0f;
	words[10] = 0.0f;
	words[11] = CANVAS_FILL_NONE;
	words[12] = 0.0f;
	words[13] = 0.0f;
	words[14] = 0.0f;
	words[15] = 0.0f;

	/*
	 * Radial: circles of a negative radius, or the same two circles, paint
	 * nothing; a leading factor small against the circles' size makes the
	 * quadratic linear.
	 */
	if (gradient->kind == VEC_GRADIENT_RADIAL) {
		if (gradient->focal_radius < 0.0f || gradient->radius < 0.0f)
			return;
		dx = (double)gradient->center.x - (double)gradient->focal.x;
		dy = (double)gradient->center.y - (double)gradient->focal.y;
		change = (double)gradient->radius - (double)gradient->focal_radius;
		scale = dx * dx + dy * dy + change * change;
		if (scale < 1.0e-12 * ((double)gradient->radius * (double)gradient->radius + 1.0))
			return;
		a = dx * dx + dy * dy - change * change;
		if (fabs(a) <= 1.0e-6 * scale)
			a = 0.0;
		words[8] = gradient->focal.x;
		words[9] = gradient->focal.y;
		words[10] = gradient->focal_radius;
		words[11] = CANVAS_FILL_RADIAL;
		words[12] = (float)dx;
		words[13] = (float)dy;
		words[14] = (float)change;
		words[15] = (float)a;
		return;
	}

	/* Conic: the centre and the start in turns. */
	if (gradient->kind == VEC_GRADIENT_CONIC) {
		turns = (double)gradient->start_angle / 6.28318530717958647692;
		words[8] = gradient->center.x;
		words[9] = gradient->center.y;
		words[10] = (float)(turns - floor(turns));
		words[11] = CANVAS_FILL_CONIC;
		return;
	}

	/* Linear: a line of no length paints the last stop everywhere. */
	words[11] = CANVAS_FILL_LINEAR;
	dx = (double)gradient->end.x - (double)gradient->start.x;
	dy = (double)gradient->end.y - (double)gradient->start.y;
	length_squared = dx * dx + dy * dy;
	if (length_squared < 1.0e-12) {
		words[10] = 1.0f;
		return;
	}
	words[8] = (float)(((double)matrix->a * dx + (double)matrix->b * dy) / length_squared);
	words[9] = (float)(((double)matrix->c * dx + (double)matrix->d * dy) / length_squared);
	words[10] = (float)((((double)matrix->e - (double)gradient->start.x) * dx + ((double)matrix->f - (double)gradient->start.y) * dy) / length_squared);
}

/*
 * The sampled picture fragment shader's words for a fill whose part is at the
 * place row holds, x in its low 16 bits and y above (canvas-texture.frag): the
 * matrix from the pixel's centre into the part, the global alpha and whether
 * it is smoothed, where the part is and its size, which directions repeat and
 * the place's size.
 */
static void
canvas_texture_words(
	const struct canvas_fill *fill,
	uint32_t row,
	float *words)
{
	const struct canvas_sampling *sampling;
	const struct vec_matrix *matrix;
	double left;
	double top;

	/* The matrix into the part's pixels. */
	sampling = &fill->sampling;
	matrix = &sampling->inverse;
	words[0] = matrix->a;
	words[1] = matrix->c;
	words[2] = matrix->e - (float)sampling->part[0];
	words[3] = (float)fill->alpha;
	words[4] = matrix->b;
	words[5] = matrix->d;
	words[6] = matrix->f - (float)sampling->part[1];
	words[7] = sampling->smooth ? 1.0f : 0.0f;

	/* The part's place and size. */
	words[8] = (float)(row & 0xffffU);
	words[9] = (float)(row >> 16);
	words[10] = (float)(sampling->part[2] - sampling->part[0]);
	words[11] = (float)(sampling->part[3] - sampling->part[1]);

	/* The directions that repeat, and the place's texels; a pattern's points are not kept on a rectangle. */
	words[12] = sampling->repeat_x ? 1.0f : 0.0f;
	words[13] = sampling->repeat_y ? 1.0f : 0.0f;
	words[14] = 1.0f / (float)PAINT_GPU_CANVAS_RESIDENT_SIDE;
	words[15] = 1.0f / (float)PAINT_GPU_CANVAS_RESIDENT_SIDE;
	words[16] = -1.0e9f;
	words[17] = -1.0e9f;
	words[18] = 1.0e9f;
	words[19] = 1.0e9f;
	if (!sampling->held)
		return;

	/* A picture drawn in a rectangle: the matrix goes on into the picture, its edge pixels held, the points kept on the rectangle. */
	left = sampling->sx - (double)sampling->part[0];
	top = sampling->sy - (double)sampling->part[1];
	words[0] = (float)((double)matrix->a / sampling->scale_x);
	words[1] = (float)((double)matrix->c / sampling->scale_x);
	words[2] = (float)(((double)matrix->e - sampling->dx) / sampling->scale_x + left);
	words[4] = (float)((double)matrix->b / sampling->scale_y);
	words[5] = (float)((double)matrix->d / sampling->scale_y);
	words[6] = (float)(((double)matrix->f - sampling->dy) / sampling->scale_y + top);
	words[12] = -1.0f;
	words[13] = -1.0f;
	words[16] = (float)((sampling->limits[0] - sampling->dx) / sampling->scale_x + left);
	words[17] = (float)((sampling->limits[1] - sampling->dy) / sampling->scale_y + top);
	words[18] = (float)((sampling->limits[2] - sampling->dx) / sampling->scale_x + left);
	words[19] = (float)((sampling->limits[3] - sampling->dy) / sampling->scale_y + top);
}

/* Adds an instance to a job, in its last draw when that draws the same way; 0 without memory. */
static int
canvas_instance_add(
	struct paint_canvases *canvases,
	struct paint_canvas_job *job,
	int pipeline,
	const struct canvas_fill *fill,
	uint32_t row,
	const struct paint_canvas_instance *instance)
{
	struct paint_canvas_draw draw;
	struct paint_canvas_draw *last;
	int error;

	/* The instance. */
	error = wb_vector_push(&canvases->staged, instance);
	if (error != 0)
		return 0;

	/* The job's last draw goes on when it draws the same way. */
	if (job->draw_count > 0U) {
		last = wb_vector_at(&canvases->draws, canvases->draws.count - 1U);
		if (last->pipeline == pipeline && last->fill == fill && last->row == row) {
			last->count++;
			return 1;
		}
	}

	/* A new draw for another way. */
	draw.pipeline = pipeline;
	draw.fill = fill;
	draw.row = row;
	draw.first = canvases->staged.count - 1U;
	draw.count = 1U;
	error = wb_vector_push(&canvases->draws, &draw);
	if (error != 0)
		return 0;
	job->draw_count++;
	return 1;
}

/* Empties a band. */
static void
canvas_shelf_reset(
	struct paint_canvas_shelf *shelf)
{
	shelf->x = 0U;
	shelf->y = shelf->top;
	shelf->height = 0U;
}

/* Takes a rectangle on a band's shelves; 0, with the band as it was, when it does not fit. */
static int
canvas_shelf_take(
	struct paint_canvas_shelf *shelf,
	uint32_t width,
	uint32_t height,
	uint32_t *x,
	uint32_t *y)
{
	uint32_t left;
	uint32_t top;
	uint32_t tall;

	/* Wider than the band never fits. */
	if (width > shelf->width)
		return 0;

	/* A new row when the current one has no room beside what it holds. */
	left = shelf->x;
	top = shelf->y;
	tall = shelf->height;
	if (left + width > shelf->width) {
		top += tall;
		left = 0U;
		tall = 0U;
	}
	if (top + height > shelf->bottom)
		return 0;

	/* The rectangle, and where the next one goes. */
	*x = left;
	*y = top;
	shelf->x = left + width;
	shelf->y = top;
	shelf->height = height > tall ? height : tall;
	return 1;
}

/* The slot a serial starts looking at in a table of a capacity that is a power of two. */
static size_t
canvas_glyphs_hash(
	uint64_t serial,
	size_t capacity)
{
	return (size_t)((serial * 0x9e3779b97f4a7c15ULL) >> 32) & (capacity - 1U);
}

/* Finds the place of the glyph mask of a serial; 0 when it has none. */
static int
canvas_glyphs_find(
	const struct paint_canvases *canvases,
	uint64_t serial,
	uint32_t *x,
	uint32_t *y)
{
	size_t at;

	/* No table yet. */
	if (canvases->table_capacity == 0U)
		return 0;

	/* The slots from the serial's, up to an empty one. */
	for (at = canvas_glyphs_hash(serial, canvases->table_capacity);
	     canvases->table[at].serial != 0U;
	     at = (at + 1U) & (canvases->table_capacity - 1U)) {
		if (canvases->table[at].serial != serial)
			continue;
		*x = canvases->table[at].x;
		*y = canvases->table[at].y;
		return 1;
	}
	return 0;
}

/* Remembers where a glyph mask went; 0 without memory. */
static int
canvas_glyphs_add(
	struct paint_canvases *canvases,
	uint64_t serial,
	uint32_t x,
	uint32_t y)
{
	struct paint_canvas_glyph glyph;
	size_t capacity;
	int rebuilt;

	/* A table at most half full. */
	if (2U * (canvases->table_count + 1U) > canvases->table_capacity) {
		capacity = canvases->table_capacity == 0U ? CANVAS_GLYPHS_MIN : 2U * canvases->table_capacity;
		rebuilt = canvas_glyphs_rebuild(canvases, capacity, canvases->table_count);
		if (!rebuilt)
			return 0;
	}

	/* The glyph. */
	glyph.serial = serial;
	glyph.x = x;
	glyph.y = y;
	glyph.order = canvases->table_count;
	canvas_glyphs_insert(canvases->table, canvases->table_capacity, &glyph);
	canvases->table_count++;
	return 1;
}

/* Puts a glyph into the first empty slot from its serial's. */
static void
canvas_glyphs_insert(
	struct paint_canvas_glyph *table,
	size_t capacity,
	const struct paint_canvas_glyph *glyph)
{
	size_t at;

	/* The table is never full. */
	at = canvas_glyphs_hash(glyph->serial, capacity);
	while (table[at].serial != 0U)
		at = (at + 1U) & (capacity - 1U);
	table[at] = *glyph;
}

/*
 * Makes the table anew with a capacity, keeping the first keep glyphs placed
 * (those placed later are taken back); 0, with the table as it was, without
 * memory.
 */
static int
canvas_glyphs_rebuild(
	struct paint_canvases *canvases,
	size_t capacity,
	size_t keep)
{
	struct paint_canvas_glyph *table;
	size_t at;

	/* Nothing to take back and no change of size. */
	if (capacity == canvases->table_capacity && keep == canvases->table_count)
		return 1;
	if (capacity == 0U)
		return 1;

	/* A new table with the glyphs kept. */
	table = calloc(capacity, sizeof(*table));
	if (table == NULL)
		return 0;
	for (at = 0; at < canvases->table_capacity; at++) {
		if (canvases->table[at].serial != 0U && canvases->table[at].order < keep)
			canvas_glyphs_insert(table, capacity, &canvases->table[at]);
	}
	free(canvases->table);
	canvases->table = table;
	canvases->table_capacity = capacity;
	canvases->table_count = keep;
	return 1;
}

/*
 * Empties the glyphs' band and its table, and puts the texel of 1 that the
 * quads without a mask read at its first place.
 */
static void
canvas_glyphs_empty(
	struct paint_canvases *canvases)
{
	uint32_t x;
	uint32_t y;
	int fits;

	/* The table and the band. */
	if (canvases->table != NULL)
		memset(canvases->table, 0, canvases->table_capacity * sizeof(*canvases->table));
	canvases->table_count = 0U;
	canvas_shelf_reset(&canvases->glyphs);

	/* The texel of 1 at (0, 0). */
	fits = canvas_shelf_take(&canvases->glyphs, 1U, 1U, &x, &y);
	if (fits && canvases->masks.map != NULL) {
		canvases->masks.map[(size_t)y * canvases->masks.pitch + x] = 0xffU;
		canvases->masks.written = 1;
	}
}

/* Makes the masks' place when there is none, with its texel of 1; 0 when it cannot be made. */
static int
canvas_masks_ready(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases)
{
	VkResult error;

	/* One made before. */
	if (canvases->masks.image != VK_NULL_HANDLE)
		return 1;

	/* A new one, with no glyph placed. */
	error = canvas_store_create(gpu, canvases, &canvases->masks, VK_FORMAT_R8_UNORM, PAINT_GPU_CANVAS_MASKS_WIDTH, PAINT_GPU_CANVAS_MASKS_HEIGHT);
	if (error != VK_SUCCESS)
		return 0;
	canvas_glyphs_empty(canvases);
	return 1;
}

/*
 * Makes a place the shaders read: a linear image the host writes, mapped for
 * good, in the layout it is made in (canvas_fresh lists it), with its set.
 * When it fails what was made is destroyed.
 */
static VkResult
canvas_store_create(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	struct paint_canvas_store *store,
	VkFormat format,
	uint32_t width,
	uint32_t height)
{
	VkImageCreateInfo image;
	VkMemoryRequirements requirements;
	VkImageSubresource subresource;
	VkSubresourceLayout layout;
	VkImageViewCreateInfo view;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorImageInfo image_info;
	VkWriteDescriptorSet write;
	void *map;
	VkResult error;

	/* The image: linear so the host writes its rows, sampled by the fragment shader. */
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = format;
	image.extent.width = width;
	image.extent.height = height;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_LINEAR;
	image.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
	image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
	gpu->operation = "vkCreateImage";
	error = vkCreateImage(gpu->device, &image, NULL, &store->image);
	if (error != VK_SUCCESS) {
		store->image = VK_NULL_HANDLE;
		return error;
	}

	/* Its memory, which the host sees and keeps coherent. */
	vkGetImageMemoryRequirements(gpu->device, store->image, &requirements);
	error = paint_gpu_memory(gpu->physical, gpu->device, &requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &store->memory, &gpu->operation);
	if (error != VK_SUCCESS) {
		store->memory = VK_NULL_HANDLE;
		canvas_store_release(gpu, canvases, store);
		return error;
	}
	store->memory_bytes = (size_t)requirements.size;

	/* Bound, and mapped for the host's writes for good. */
	gpu->operation = "vkBindImageMemory";
	error = vkBindImageMemory(gpu->device, store->image, store->memory, 0U);
	if (error == VK_SUCCESS) {
		gpu->operation = "vkMapMemory";
		error = vkMapMemory(gpu->device, store->memory, 0U, VK_WHOLE_SIZE, 0U, &map);
	}
	if (error != VK_SUCCESS) {
		canvas_store_release(gpu, canvases, store);
		return error;
	}

	/* Where the rows start and how far apart they are. */
	memset(&subresource, 0, sizeof(subresource));
	subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	vkGetImageSubresourceLayout(gpu->device, store->image, &subresource, &layout);
	store->map = (unsigned char *)map + layout.offset;
	store->pitch = (size_t)layout.rowPitch;

	/* The view the shader samples. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = store->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	gpu->operation = "vkCreateImageView";
	error = vkCreateImageView(gpu->device, &view, NULL, &store->view);
	if (error != VK_SUCCESS) {
		store->view = VK_NULL_HANDLE;
		canvas_store_release(gpu, canvases, store);
		return error;
	}

	/* The set, naming it in the general layout it is kept in. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = canvases->pool;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &gpu->set_layout;
	gpu->operation = "vkAllocateDescriptorSets";
	error = vkAllocateDescriptorSets(gpu->device, &allocate, &store->set);
	if (error != VK_SUCCESS) {
		store->set = VK_NULL_HANDLE;
		canvas_store_release(gpu, canvases, store);
		return error;
	}
	memset(&image_info, 0, sizeof(image_info));
	image_info.sampler = canvases->sampler;
	image_info.imageView = store->view;
	image_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = store->set;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &image_info;
	vkUpdateDescriptorSets(gpu->device, 1U, &write, 0U, NULL);

	/* Succeeded: the place is ready. */
	store->format = format;
	store->width = width;
	store->height = height;
	store->fresh = 1;
	store->written = 0;
	return VK_SUCCESS;
}

/* Destroys what a place has, each when it was made, and leaves it empty. */
static void
canvas_store_release(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	struct paint_canvas_store *store)
{
	/* The objects, children before the image they were made from. */
	if (store->set != VK_NULL_HANDLE)
		(void)vkFreeDescriptorSets(gpu->device, canvases->pool, 1U, &store->set);
	if (store->view != VK_NULL_HANDLE)
		vkDestroyImageView(gpu->device, store->view, NULL);
	if (store->image != VK_NULL_HANDLE)
		vkDestroyImage(gpu->device, store->image, NULL);
	if (store->memory != VK_NULL_HANDLE) {
		vkFreeMemory(gpu->device, store->memory, NULL);
		wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)store->memory_bytes);
	}
	memset(store, 0, sizeof(*store));
}

/* Writes the frame's instances into the buffer, made or grown to hold them; 0 when it cannot be made. */
static int
canvas_instances_upload(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases)
{
	size_t capacity;
	VkResult error;

	/* Nothing drawn needs no buffer. */
	if (canvases->staged.count == 0U)
		return 1;

	/* A buffer large enough (the last frame has finished). */
	if (canvases->staged.count > canvases->instance_capacity) {
		capacity = CANVAS_INSTANCES_MIN;
		while (capacity < canvases->staged.count)
			capacity *= 2U;
		canvas_instances_free(gpu, canvases);
		error = canvas_instances_make(gpu, canvases, capacity);
		if (error != VK_SUCCESS) {
			canvas_instances_free(gpu, canvases);
			return 0;
		}
	}
	memcpy((unsigned char *)canvases->instance_map + CANVAS_CORNER_BYTES, canvases->staged.items, canvases->staged.count * sizeof(struct paint_canvas_instance));
	return 1;
}

/* Makes the buffer of the corners and capacity instances, mapped for good. */
static VkResult
canvas_instances_make(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	size_t capacity)
{
	VkBufferCreateInfo buffer;
	VkMemoryRequirements requirements;
	VkResult error;

	/* The buffer. */
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = (VkDeviceSize)(CANVAS_CORNER_BYTES + capacity * sizeof(struct paint_canvas_instance));
	buffer.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	gpu->operation = "vkCreateBuffer";
	error = vkCreateBuffer(gpu->device, &buffer, NULL, &canvases->instances);
	if (error != VK_SUCCESS) {
		canvases->instances = VK_NULL_HANDLE;
		return error;
	}

	/* Its memory. */
	vkGetBufferMemoryRequirements(gpu->device, canvases->instances, &requirements);
	error = paint_gpu_memory(gpu->physical, gpu->device, &requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &canvases->instance_memory, &gpu->operation);
	if (error != VK_SUCCESS) {
		canvases->instance_memory = VK_NULL_HANDLE;
		return error;
	}
	canvases->instance_memory_bytes = (size_t)requirements.size;

	/* Bound, mapped for good, with the corners, which do not change. */
	gpu->operation = "vkBindBufferMemory";
	error = vkBindBufferMemory(gpu->device, canvases->instances, canvases->instance_memory, 0U);
	if (error != VK_SUCCESS)
		return error;
	gpu->operation = "vkMapMemory";
	error = vkMapMemory(gpu->device, canvases->instance_memory, 0U, VK_WHOLE_SIZE, 0U, &canvases->instance_map);
	if (error != VK_SUCCESS)
		return error;
	memcpy(canvases->instance_map, canvas_corners, sizeof(canvas_corners));

	/* Succeeded: room for capacity instances. */
	canvases->instance_capacity = capacity;
	return VK_SUCCESS;
}

/* Releases the instances' buffer and its memory, where made. */
static void
canvas_instances_free(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases)
{
	if (canvases->instances != VK_NULL_HANDLE)
		vkDestroyBuffer(gpu->device, canvases->instances, NULL);
	if (canvases->instance_memory != VK_NULL_HANDLE) {
		vkFreeMemory(gpu->device, canvases->instance_memory, NULL);
		wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)canvases->instance_memory_bytes);
	}
	canvases->instances = VK_NULL_HANDLE;
	canvases->instance_memory = VK_NULL_HANDLE;
	canvases->instance_memory_bytes = 0;
	canvases->instance_map = NULL;
	canvases->instance_capacity = 0;
}

/* Makes the host's writes to a place visible to the fragment shader, when it wrote it since the last barrier. */
static void
canvas_store_barrier(
	VkCommandBuffer commands,
	struct paint_canvas_store *store)
{
	VkImageMemoryBarrier barrier;

	/* Nothing written. */
	if (!store->written)
		return;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = store->image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	store->written = 0;
}

/* Records one job's pass: cleared to the ground or loaded, then its draws in the job's area. */
static void
canvas_job_record(
	struct paint_gpu *gpu,
	struct paint_canvases *canvases,
	VkCommandBuffer commands,
	struct paint_canvas_job *job)
{
	const struct paint_gpu_texture *texture;
	const struct paint_canvas_draw *draw;
	const struct paint_canvas_store *store;
	VkRenderPassBeginInfo pass;
	VkClearValue clear;
	VkViewport viewport;
	VkRect2D scissor;
	VkBuffer buffers[2];
	VkDeviceSize offsets[2];
	VkDescriptorSet set;
	VkDescriptorSet bound;
	uint32_t ground;
	float size[4];
	float words[CANVAS_TEXTURE_WORDS];
	VkDescriptorSet second;
	uint32_t length;
	size_t index;
	int picture;

	/* The ground premultiplied as the pictures' texels are. */
	texture = wb_vector_at(&gpu->textures->table, job->texture);
	paint_gpu_premultiply_row(&ground, &job->frame->ground, 1U);
	memset(&clear, 0, sizeof(clear));
	clear.color.float32[0] = (float)((ground >> 16) & 0xffU) / 255.0f;
	clear.color.float32[1] = (float)((ground >> 8) & 0xffU) / 255.0f;
	clear.color.float32[2] = (float)(ground & 0xffU) / 255.0f;
	clear.color.float32[3] = (float)(ground >> 24) / 255.0f;

	/* The draws stay inside the job's area; a clear clears the whole picture. */
	memset(&scissor, 0, sizeof(scissor));
	scissor.offset.x = job->area[0];
	scissor.offset.y = job->area[1];
	scissor.extent.width = (uint32_t)(job->area[2] - job->area[0]);
	scissor.extent.height = (uint32_t)(job->area[3] - job->area[1]);
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass = job->clear ? canvases->pass_clear : canvases->pass_load;
	pass.framebuffer = texture->canvas->framebuffer;
	pass.renderArea = scissor;
	pass.clearValueCount = 1U;
	pass.pClearValues = &clear;
	vkCmdBeginRenderPass(commands, &pass, VK_SUBPASS_CONTENTS_INLINE);
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)texture->width;
	viewport.height = (float)texture->height;
	viewport.maxDepth = 1.0f;
	vkCmdSetViewport(commands, 0U, 1U, &viewport);
	vkCmdSetScissor(commands, 0U, 1U, &scissor);

	/* The corners and the instances. */
	if (job->draw_count > 0U) {
		buffers[0] = canvases->instances;
		buffers[1] = canvases->instances;
		offsets[0] = 0U;
		offsets[1] = (VkDeviceSize)CANVAS_CORNER_BYTES;
		vkCmdBindVertexBuffers(commands, 0U, 2U, buffers, offsets);
	}

	/* Each draw: its pipeline, the place it reads (the flat one reads none) and the sizes. */
	bound = VK_NULL_HANDLE;
	for (index = 0; index < job->draw_count; index++) {
		draw = wb_vector_at(&canvases->draws, job->draw_first + index);
		vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, canvases->pipelines[draw->pipeline]);
		store = &canvases->masks;
		picture = canvas_pipeline_picture(draw->pipeline);
		if (picture)
			store = &canvases->pictures;
		if (draw->pipeline == CANVAS_PIPELINE_IMAGE)
			store = &canvases->residents;
		set = store->set;
		size[0] = (float)texture->width;
		size[1] = (float)texture->height;
		size[2] = 1.0f / (float)store->width;
		size[3] = 1.0f / (float)store->height;

		/*
		 * A gradient's reads the masks and the ramps, a sampled picture's the masks and the placed pictures, by a layout
		 * of their own, whose words the others' do not keep.
		 */
		if (draw->pipeline == CANVAS_PIPELINE_GRADIENT || draw->pipeline == CANVAS_PIPELINE_TEXTURE) {
			if (draw->pipeline == CANVAS_PIPELINE_GRADIENT) {
				second = canvases->pictures.set;
				length = CANVAS_FILL_WORDS * (uint32_t)sizeof(float);
				canvas_fill_words(draw->fill, draw->row, words);
			} else {
				second = canvases->residents.set;
				length = CANVAS_TEXTURE_WORDS * (uint32_t)sizeof(float);
				canvas_texture_words(draw->fill, draw->row, words);
			}
			vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, canvases->gradient_layout, 0U, 1U, &set, 0U, NULL);
			vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, canvases->gradient_layout, 1U, 1U, &second, 0U, NULL);
			bound = VK_NULL_HANDLE;
			vkCmdPushConstants(commands, canvases->gradient_layout, VK_SHADER_STAGE_VERTEX_BIT, 0U, sizeof(size), size);
			vkCmdPushConstants(commands, canvases->gradient_layout, VK_SHADER_STAGE_FRAGMENT_BIT, (uint32_t)sizeof(size), length, words);
			vkCmdDraw(commands, CANVAS_CORNERS, (uint32_t)draw->count, 0U, (uint32_t)draw->first);
			continue;
		}
		if (draw->pipeline != CANVAS_PIPELINE_FLAT && set != bound) {
			vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, canvases->layout, 0U, 1U, &set, 0U, NULL);
			bound = set;
		}
		vkCmdPushConstants(commands, canvases->layout, VK_SHADER_STAGE_VERTEX_BIT, 0U, sizeof(size), size);
		vkCmdDraw(commands, CANVAS_CORNERS, (uint32_t)draw->count, 0U, (uint32_t)draw->first);
	}
	vkCmdEndRenderPass(commands);

	/* The job is drawn once, and counted. */
	job->recorded = 1;
	wb_stats_add(WB_STAT_GPU_CANVAS_PASSES_COUNT, 1);
	if (job->clear)
		wb_stats_add(WB_STAT_GPU_CANVAS_REDRAWS_COUNT, 1);
}
