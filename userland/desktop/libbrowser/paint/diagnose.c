/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GPU renderer's measuring and checking modes (paint/diagnose.h says
 * what each environment variable does).  Nothing is made, and the renderer
 * does no more than test a pointer and a number, when none is set.  Only the
 * drawing thread touches the state, with the renderer.
 */

#include "paint/diagnose.h"
#include "paint/damage.h"
#include "paint/layer.h"

#include "base/stats.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes of a frame's line: its head and a few dozen bytes for each kind. */
#define DIAGNOSE_LINE_MAX	1024U

/* The kinds of item a frame's line counts apart (GPUFRAME), in the order it writes them. */
enum diagnose_kind {
	DIAGNOSE_OPAQUE,	/* a plain rectangle of an opaque color, on whole pixels, without a rounded clip */
	DIAGNOSE_TINT,		/* a plain rectangle of a see-through color */
	DIAGNOSE_ROUND,		/* a rounded rectangle of an opaque color */
	DIAGNOSE_ROUND_TINT,	/* a rounded rectangle of a see-through color */
	DIAGNOSE_SHADOW,	/* a piece of a shadow */
	DIAGNOSE_ROUND_CLIP,	/* a plain opaque rectangle cut by a rounded clip */
	DIAGNOSE_FRACTION,	/* a plain opaque rectangle not on whole pixels */
	DIAGNOSE_IMAGE,		/* an image, or the hole of a video */
	DIAGNOSE_GLYPH,		/* a glyph */
	DIAGNOSE_LAYER,		/* a picture composed, a backdrop or a blend (its scissor) */
	DIAGNOSE_KINDS
};

/* The names the line writes the kinds by, in the order of enum diagnose_kind. */
static const char *const diagnose_kind_names[] = {
	"opaque", "tint", "round", "round_tint", "shadow", "round_clip", "fraction", "image", "glyph", "layer"
};
_Static_assert(sizeof(diagnose_kind_names) / sizeof(diagnose_kind_names[0]) == DIAGNOSE_KINDS, "a name for each kind");

/*
 * The state of the modes of one renderer: which are on, the scroll of the
 * frame staged last (to tell a frame whose scroll changed), and the check's
 * image, passes and the two buffers the two drawings are copied into.
 */
struct paint_diagnose {
	int profile;
	int check;

	/* The scroll of the frame staged last, and whether the frame staged now changed it. */
	int has_scroll;
	layout_unit scroll_y;
	layout_unit pin_scroll;
	layout_unit roll_y;
	int roll_set;
	int scrolled;

	/* The lists of the frames compared, when the counters are on. */
	struct paint_damage_tracker damage;

	/*
	 * The line of the frame staged now (the profile): waiting to be written
	 * once it is recorded, its items by kind, its passes, and the draws and
	 * changes of pipeline counted while it is recorded.  lines is the number
	 * of lines written; told says the last line's frame has not yet been told
	 * submitted or not, and last how the frame of the line before it ended.
	 */
	int staged;
	int untold;
	int last;
	unsigned long lines;
	double kind_pixels[DIAGNOSE_KINDS];
	unsigned long kind_count[DIAGNOSE_KINDS];
	int64_t passes;
	unsigned long draws;
	unsigned long switches;

	/*
	 * The check's objects, for the extent they were made at; failed says
	 * they could not be made (said once, and no frame is checked), pending
	 * that a frame's two copies wait to be compared, and the counts are of
	 * the frames compared and of those that differed.
	 */
	int failed;
	VkExtent2D extent;
	VkImage image;
	VkDeviceMemory memory;
	size_t memory_bytes;
	VkImageView view;
	VkFramebuffer framebuffer;
	VkRenderPass clear_pass;
	VkRenderPass load_pass;
	VkBuffer buffer[2];
	VkDeviceMemory buffer_memory[2];
	size_t buffer_bytes[2];
	uint32_t *map[2];
	int pending;
	unsigned long frames;
	unsigned long bad_frames;
};

/*
 * The counters of a frame, one of each for a frame whose scroll stayed
 * (index 0) and for one whose scroll changed (index 1).
 */
static const enum wb_stat diagnose_frames[2] = { WB_STAT_GPU_STILL_FRAMES_COUNT, WB_STAT_GPU_SCROLL_FRAMES_COUNT };
static const enum wb_stat diagnose_screen[2] = { WB_STAT_GPU_STILL_SCREEN_PIXELS, WB_STAT_GPU_SCROLL_SCREEN_PIXELS };
static const enum wb_stat diagnose_rect[2] = { WB_STAT_GPU_STILL_RECT_PIXELS, WB_STAT_GPU_SCROLL_RECT_PIXELS };
static const enum wb_stat diagnose_glyph[2] = { WB_STAT_GPU_STILL_GLYPH_PIXELS, WB_STAT_GPU_SCROLL_GLYPH_PIXELS };
static const enum wb_stat diagnose_image[2] = { WB_STAT_GPU_STILL_IMAGE_PIXELS, WB_STAT_GPU_SCROLL_IMAGE_PIXELS };
static const enum wb_stat diagnose_layer[2] = { WB_STAT_GPU_STILL_LAYER_PIXELS, WB_STAT_GPU_SCROLL_LAYER_PIXELS };
static const enum wb_stat diagnose_opaque[2] = { WB_STAT_GPU_STILL_OPAQUE_PIXELS, WB_STAT_GPU_SCROLL_OPAQUE_PIXELS };
static const enum wb_stat diagnose_passes[2] = { WB_STAT_GPU_STILL_PASSES_COUNT, WB_STAT_GPU_SCROLL_PASSES_COUNT };
static const enum wb_stat diagnose_render[2] = { WB_STAT_GPU_STILL_RENDER_PIXELS, WB_STAT_GPU_SCROLL_RENDER_PIXELS };

/* The counter of each reason a frame's damage was the whole target, from the first reason after PAINT_DAMAGE_PART. */
static const enum wb_stat diagnose_reasons[] = {
	WB_STAT_GPU_DAMAGE_FULL_MANY_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_FIRST_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_TURNED_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_SPLIT_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_VIDEO_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_DROPPED_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_SIZE_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_ATLAS_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_CANVAS_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_SCROLL_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_SKIPPED_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_MEMORY_COUNT
};
_Static_assert(sizeof(diagnose_reasons) / sizeof(diagnose_reasons[0]) == PAINT_DAMAGE_MEMORY, "a counter for each reason");

static int diagnose_set(const char *name);
static int diagnose_draw_mode(void);
static void diagnose_count(struct paint_gpu *gpu, int scrolled, VkExtent2D extent);
static enum diagnose_kind diagnose_instance_kind(const struct gpu_instance *instance);
static void diagnose_kind_add(struct paint_diagnose *diagnose, enum diagnose_kind kind, double pixels);
static double diagnose_clipped(const float *rect, VkExtent2D extent);
static void diagnose_passes_count(struct paint_gpu *gpu, int scrolled, VkExtent2D extent);
static void diagnose_damage(struct paint_gpu *gpu, const struct paint_scroll *scroll, VkExtent2D extent, uint32_t canvas);
static VkResult diagnose_check_make(struct paint_gpu *gpu, VkExtent2D extent);
static VkResult diagnose_check_image(struct paint_gpu *gpu, VkExtent2D extent);
static VkResult diagnose_check_buffer(struct paint_gpu *gpu, VkExtent2D extent, int which);
static void diagnose_check_free(struct paint_gpu *gpu);
static void diagnose_check_copy(struct paint_gpu *gpu, VkCommandBuffer commands, VkImage image, VkImageLayout layout, VkExtent2D extent, int which);
static void diagnose_check_compare(struct paint_diagnose *diagnose);

/*
 * Reads the environment and turns on what it asks for: the drawing way into
 * gpu->draw_mode, and the state of the counters and of the check, which stays
 * NULL when neither is asked for.
 */
void
paint_diagnose_open(
	struct paint_gpu *gpu)
{
	struct paint_diagnose *diagnose;
	int profile;
	int check;

	/* The way of drawing, which needs no state. */
	gpu->draw_mode = diagnose_draw_mode();

	/* The counters and the check, which do. */
	profile = diagnose_set("BROWSER_GPU_PROFILE");
	check = diagnose_set("BROWSER_GPU_CHECK");
	if (!profile && !check)
		return;

	/* Without the memory for it the renderer draws as usual, unmeasured. */
	diagnose = calloc(1U, sizeof(*diagnose));
	if (diagnose == NULL)
		return;
	diagnose->profile = profile;
	diagnose->check = check;
	diagnose->last = PAINT_GPU_UNREPORTED;
	paint_damage_open(&diagnose->damage);
	gpu->diagnose = diagnose;
}

/*
 * Releases the state and the check's objects, saying how the check ended.
 * The device is idle.
 */
void
paint_diagnose_close(
	struct paint_gpu *gpu)
{
	struct paint_diagnose *diagnose;

	/* Nothing was asked for. */
	diagnose = gpu->diagnose;
	if (diagnose == NULL)
		return;

	/* The last word of the check. */
	if (diagnose->check && diagnose->frames != 0UL)
		fprintf(stderr, "browser: gpu check: %lu frames compared, %lu differed\n", diagnose->frames, diagnose->bad_frames);

	/* The objects, and the state. */
	diagnose_check_free(gpu);
	paint_damage_close(&diagnose->damage);
	free(diagnose);
	gpu->diagnose = NULL;
}

/*
 * Takes note of the frame staged now, over a canvas pixel: whether its scroll
 * changed, and, when the counters are on, the pixels and passes of its
 * drawing and what of it differs from the frame before.
 */
void
paint_diagnose_frame(
	struct paint_gpu *gpu,
	const struct paint_scroll *scroll,
	VkExtent2D extent,
	uint32_t canvas)
{
	struct paint_diagnose *diagnose;

	diagnose = gpu->diagnose;

	/* A frame whose scroll is not the last one's (the first frame has none to differ from). */
	diagnose->scrolled = 0;
	if (diagnose->has_scroll && diagnose->scroll_y != scroll->scroll_y)
		diagnose->scrolled = 1;
	if (diagnose->has_scroll && diagnose->pin_scroll != scroll->pin_scroll)
		diagnose->scrolled = 1;
	if (diagnose->has_scroll && (diagnose->roll_y != scroll->roll_y || diagnose->roll_set != scroll->roll_set))
		diagnose->scrolled = 1;
	diagnose->has_scroll = 1;
	diagnose->scroll_y = scroll->scroll_y;
	diagnose->pin_scroll = scroll->pin_scroll;
	diagnose->roll_y = scroll->roll_y;
	diagnose->roll_set = scroll->roll_set;

	/* The counters. */
	if (!diagnose->profile)
		return;
	diagnose->staged = 1;
	diagnose->draws = 0;
	diagnose->switches = 0;
	memset(diagnose->kind_pixels, 0, sizeof(diagnose->kind_pixels));
	memset(diagnose->kind_count, 0, sizeof(diagnose->kind_count));
	diagnose_count(gpu, diagnose->scrolled, extent);
	diagnose_passes_count(gpu, diagnose->scrolled, extent);
	diagnose_damage(gpu, scroll, extent, canvas);
}

/*
 * Takes note of how the frame recorded last ended: the two copies of the
 * check are compared when it was submitted (it has finished by now) and
 * forgotten when it was not, and so is the list the next frame is compared
 * with.
 */
void
paint_diagnose_submitted(
	struct paint_gpu *gpu,
	int submitted)
{
	struct paint_diagnose *diagnose;

	/* Nothing is kept of frames without the modes. */
	diagnose = gpu->diagnose;
	if (diagnose == NULL)
		return;

	/* The list of the frame. */
	paint_damage_submitted(&diagnose->damage, submitted);

	/* How the frame of the last line ended, which the next line tells (the first report after it is its own). */
	if (diagnose->untold) {
		diagnose->untold = 0;
		diagnose->last = submitted;
	}

	/* No copies of the check waiting. */
	if (!diagnose->pending)
		return;
	diagnose->pending = 0;

	/* A frame that was not run has nothing to compare. */
	if (submitted <= 0)
		return;
	diagnose_check_compare(diagnose);
}

/*
 * Counts a draw of the frame's drawing for its line, with whether it changed
 * the pipeline the draw before it had.  The check's second drawing is not
 * counted.
 */
void
paint_diagnose_draw(
	struct paint_gpu *gpu,
	int switched)
{
	struct paint_diagnose *diagnose;

	/* Only the profile counts, and only the frame's own drawing. */
	diagnose = gpu->diagnose;
	if (diagnose == NULL || !diagnose->profile || gpu->long_only)
		return;

	/* The draw, and the change of pipeline. */
	diagnose->draws++;
	if (switched)
		diagnose->switches++;
}

/*
 * Writes the line of the frame recorded now (ZBROWSER GPUFRAME), of a target
 * of an extent.  The presenter writes the frame's wait (ZBROWSER FENCE)
 * without a number, so the two are matched by their order alone: the drawing
 * thread waits for a frame before it records the next one, so a FENCE line
 * belongs to the last GPUFRAME line before it, and a frame that was not
 * submitted (the next line's last=0) has none.  This holds for one window.
 */
void
paint_diagnose_recorded(
	struct paint_gpu *gpu,
	VkExtent2D extent)
{
	struct paint_diagnose *diagnose;
	char line[DIAGNOSE_LINE_MAX];
	int length;
	int written;
	int kind;

	/* A line for each frame staged under the profile, once. */
	diagnose = gpu->diagnose;
	if (diagnose == NULL || !diagnose->profile || !diagnose->staged)
		return;
	diagnose->staged = 0;
	diagnose->untold = 1;
	diagnose->lines++;

	/* The frame and what it took to draw. */
	length = snprintf(line, sizeof(line), "ZBROWSER GPUFRAME frame=%lu last=%d scroll_y=%.2f screen=%llu passes=%lld draws=%lu switches=%lu",
			  diagnose->lines, diagnose->last, (double)layout_to_px(diagnose->scroll_y),
			  (unsigned long long)extent.width * (unsigned long long)extent.height,
			  (long long)diagnose->passes, diagnose->draws, diagnose->switches);

	/* Its items by kind, while the line has room. */
	for (kind = 0; kind < DIAGNOSE_KINDS; kind++) {
		if (length < 0 || (size_t)length >= sizeof(line))
			break;
		written = snprintf(line + length, sizeof(line) - (size_t)length, " %s=%.0f/%lu",
				   diagnose_kind_names[kind], diagnose->kind_pixels[kind], diagnose->kind_count[kind]);
		length += written;
	}

	/* One line written at once, so that the lines of other threads do not come inside it. */
	fprintf(stderr, "%s\n", line);
}

/* Tells whether the rectangles mode leaves an instance out: anything but a rectangle, rounded ones and shadows included. */
int
paint_diagnose_skips(
	const struct gpu_instance *instance)
{
	float kind;

	/* The rectangles of the rects way. */
	kind = instance->atlas[2];
	if (kind == GPU_KIND_RECT || kind == GPU_KIND_ROUND_RECT || kind == GPU_KIND_SHADOW)
		return 0;

	/* Succeeded: it is left out. */
	return 1;
}

/*
 * Records the copy of the frame just drawn and turns the renderer to the
 * check's image: its passes and framebuffer take the place of the target's,
 * to be recorded again (paint_check_end puts them back).  0 when the frame
 * is not checked (the check is off, the target cannot be copied out of, or
 * the check's objects cannot be made).
 */
int
paint_check_begin(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	VkExtent2D extent,
	struct paint_check_target *saved,
	VkFramebuffer *framebuffer)
{
	struct paint_diagnose *diagnose;
	VkResult error;

	/* No check, or one that already could not be made. */
	diagnose = gpu->diagnose;
	if (diagnose == NULL || !diagnose->check || diagnose->failed)
		return 0;

	/* The frame must be copied out of the target. */
	if (gpu->target_image == VK_NULL_HANDLE || !gpu->target_copy) {
		diagnose->failed = 1;
		fprintf(stderr, "browser: gpu check: the target cannot be copied out of\n");
		return 0;
	}

	/* The check's objects at this extent. */
	error = diagnose_check_make(gpu, extent);
	if (error != VK_SUCCESS) {
		diagnose->failed = 1;
		fprintf(stderr, "browser: gpu check: cannot be made (%d)\n", (int)error);
		return 0;
	}

	/* The first drawing into the first buffer. */
	diagnose_check_copy(gpu, commands, gpu->target_image, gpu->final_layout, extent, 0);

	/* The check's image and passes in the place of the target's. */
	saved->pass = gpu->pass;
	saved->split_first = gpu->split_first;
	saved->split_middle = gpu->split_middle;
	saved->split_last = gpu->split_last;
	saved->target_image = gpu->target_image;
	gpu->pass = diagnose->clear_pass;
	gpu->split_first = diagnose->clear_pass;
	gpu->split_middle = diagnose->load_pass;
	gpu->split_last = diagnose->load_pass;
	gpu->target_image = diagnose->image;
	*framebuffer = diagnose->framebuffer;

	/* The second drawing takes no short way: every item that has one takes the long shader, which the first is compared with. */
	gpu->long_only = 1;

	/* Succeeded: the frame is recorded again into *framebuffer. */
	return 1;
}

/*
 * Records the copy of the second drawing and puts the target's passes and
 * image back; the two copies are compared once the frame has finished.
 */
void
paint_check_end(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	VkExtent2D extent,
	const struct paint_check_target *saved)
{
	struct paint_diagnose *diagnose;

	/* The second drawing, which its pass left as a copy's source, into the second buffer. */
	diagnose = gpu->diagnose;
	diagnose_check_copy(gpu, commands, diagnose->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, extent, 1);

	/* The target's own again. */
	gpu->pass = saved->pass;
	gpu->split_first = saved->split_first;
	gpu->split_middle = saved->split_middle;
	gpu->split_last = saved->split_last;
	gpu->target_image = saved->target_image;
	gpu->long_only = 0;
	diagnose->pending = 1;
}

/* Tells whether an environment variable is set and not empty. */
static int
diagnose_set(
	const char *name)
{
	const char *asked;

	/* Unset or empty asks for nothing. */
	asked = getenv(name);
	if (asked == NULL || asked[0] == '\0')
		return 0;

	/* Succeeded: it is set. */
	return 1;
}

/* Reads the way of drawing BROWSER_GPU_DRAW names (all of the frame when unset or unknown). */
static int
diagnose_draw_mode(
	void)
{
	static const char *const names[] = { "none", "rects", "long", "nobackdrop", "videorgb", "noblur" };
	static const int modes[] = { PAINT_DRAW_NONE, PAINT_DRAW_RECTS, PAINT_DRAW_LONG, PAINT_DRAW_NO_BACKDROP, PAINT_DRAW_VIDEO_RGB, PAINT_DRAW_NO_BLUR };
	const char *asked;
	size_t index;
	int differs;

	/* Nothing asked: the whole frame. */
	asked = getenv("BROWSER_GPU_DRAW");
	if (asked == NULL || asked[0] == '\0')
		return PAINT_DRAW_ALL;

	/* The way of that name. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		differs = strcmp(asked, names[index]);
		if (differs == 0)
			return modes[index];
	}

	/* An unknown name draws the whole frame, and says so. */
	fprintf(stderr, "browser: BROWSER_GPU_DRAW=%s is not known (none, rects, long, nobackdrop, videorgb, noblur)\n", asked);
	return PAINT_DRAW_ALL;
}

/* Adds the pixels the page's commands fill, by the kind of thing that fills them, to the frame's counters. */
static void
diagnose_count(
	struct paint_gpu *gpu,
	int scrolled,
	VkExtent2D extent)
{
	const struct paint_gpu_command *command;
	const struct paint_gpu_job *job;
	const struct gpu_instance *instance;
	float scissor[4];
	double rect;
	double glyph;
	double image;
	double layer;
	double opaque;
	double area;
	float kind;
	size_t index;
	size_t at;
	int edge;
	int flat;

	/* Nothing filled yet. */
	rect = 0.0;
	glyph = 0.0;
	image = 0.0;
	layer = 0.0;
	opaque = 0.0;

	/* Each command of the page's drawing. */
	for (index = 0; index < gpu->commands.count; index++) {
		command = wb_vector_at(&gpu->commands, index);

		/* A picture composed, a backdrop or a blend fills its scissor. */
		if (command->kind == GPU_COMMAND_LAYER || command->kind == GPU_COMMAND_BACKDROP || command->kind == GPU_COMMAND_BLEND) {
			job = wb_vector_at(&gpu->jobs, command->first);
			for (edge = 0; edge < 4; edge++)
				scissor[edge] = (float)job->scissor[edge];
			area = diagnose_clipped(scissor, extent);
			layer += area;
			diagnose_kind_add(gpu->diagnose, DIAGNOSE_LAYER, area);
			continue;
		}

		/* The instances of a range, an image or a hole. */
		for (at = command->first; at < command->first + command->count; at++) {
			instance = wb_vector_at(&gpu->staged, at);
			area = diagnose_clipped(instance->rect, extent);
			kind = instance->atlas[2];

			/* An image from a texture of its own, or a hole a video shows through. */
			if (command->kind != GPU_COMMAND_RANGE) {
				image += area;
				diagnose_kind_add(gpu->diagnose, DIAGNOSE_IMAGE, area);
				continue;
			}

			/* A range's instances by their kinds. */
			if (kind == GPU_KIND_RECT || kind == GPU_KIND_ROUND_RECT || kind == GPU_KIND_SHADOW) {
				rect += area;
			} else if (kind == GPU_KIND_IMAGE || kind == GPU_KIND_RAMP) {
				image += area;
			} else {
				glyph += area;
			}

			/* The part of the rectangles the short way draws. */
			flat = paint_instance_flat(instance);
			if (flat)
				opaque += area;

			/* The frame's line. */
			diagnose_kind_add(gpu->diagnose, diagnose_instance_kind(instance), area);
		}
	}

	/* The frame and its pixels. */
	wb_stats_add(diagnose_frames[scrolled], 1);
	wb_stats_add(diagnose_screen[scrolled], (int64_t)extent.width * (int64_t)extent.height);
	wb_stats_add(diagnose_rect[scrolled], (int64_t)rect);
	wb_stats_add(diagnose_glyph[scrolled], (int64_t)glyph);
	wb_stats_add(diagnose_image[scrolled], (int64_t)image);
	wb_stats_add(diagnose_layer[scrolled], (int64_t)layer);
	wb_stats_add(diagnose_opaque[scrolled], (int64_t)opaque);
}

/* The pixels of a rectangle (left, top, right, bottom) inside a target of an extent. */
static double
diagnose_clipped(
	const float *rect,
	VkExtent2D extent)
{
	float left;
	float top;
	float right;
	float bottom;

	/* The rectangle cut to the target. */
	left = rect[0] > 0.0f ? rect[0] : 0.0f;
	top = rect[1] > 0.0f ? rect[1] : 0.0f;
	right = rect[2] < (float)extent.width ? rect[2] : (float)extent.width;
	bottom = rect[3] < (float)extent.height ? rect[3] : (float)extent.height;

	/* Nothing of it is inside. */
	if (right <= left || bottom <= top)
		return 0.0;

	/* Succeeded: its area. */
	return (double)(right - left) * (double)(bottom - top);
}

/* Tells which kind of a frame's line a range's instance counts as. */
static enum diagnose_kind
diagnose_instance_kind(
	const struct gpu_instance *instance)
{
	float kind;
	int edge;

	/* Everything but the rectangles and shadows is an image or a glyph. */
	kind = instance->atlas[2];
	if (kind == GPU_KIND_IMAGE || kind == GPU_KIND_RAMP)
		return DIAGNOSE_IMAGE;
	if (kind == GPU_KIND_SHADOW)
		return DIAGNOSE_SHADOW;

	/* A rounded rectangle, by whether its color is see-through. */
	if (kind == GPU_KIND_ROUND_RECT) {
		if (instance->color[3] < 1.0f)
			return DIAGNOSE_ROUND_TINT;
		return DIAGNOSE_ROUND;
	}

	/* A glyph, upright or turned. */
	if (kind != GPU_KIND_RECT)
		return DIAGNOSE_GLYPH;

	/* A plain rectangle, by what keeps it off the short way. */
	if (instance->color[3] < 1.0f)
		return DIAGNOSE_TINT;
	if (instance->clip[2] > instance->clip[0])
		return DIAGNOSE_ROUND_CLIP;
	for (edge = 0; edge < 4; edge++) {
		if (instance->rect[edge] != floorf(instance->rect[edge]))
			return DIAGNOSE_FRACTION;
	}

	/* Succeeded: a plain opaque rectangle. */
	return DIAGNOSE_OPAQUE;
}

/* Adds an item of a kind and the pixels it fills to the frame's line. */
static void
diagnose_kind_add(
	struct paint_diagnose *diagnose,
	enum diagnose_kind kind,
	double pixels)
{
	diagnose->kind_pixels[kind] += pixels;
	diagnose->kind_count[kind]++;
}

/* Adds the passes a frame is drawn in and the pixels of their render areas to the frame's counters. */
static void
diagnose_passes_count(
	struct paint_gpu *gpu,
	int scrolled,
	VkExtent2D extent)
{
	const struct paint_gpu_command *command;
	const struct paint_gpu_job *job;
	const struct paint_gpu_stage *stage;
	int64_t passes;
	int64_t pixels;
	int64_t blends;
	size_t index;
	size_t at;

	/* The page's own passes: one, and one more where a backdrop or a blend divides it (no division when nothing but rectangles, or nothing, is drawn). */
	passes = 1;
	if (gpu->draw_mode != PAINT_DRAW_NONE && gpu->draw_mode != PAINT_DRAW_RECTS) {
		for (index = 0; index < gpu->commands.count; index++) {
			command = wb_vector_at(&gpu->commands, index);
			if (command->kind == GPU_COMMAND_BACKDROP || command->kind == GPU_COMMAND_BLEND)
				passes++;
		}
	}
	pixels = passes * (int64_t)extent.width * (int64_t)extent.height;

	/* The pictures drawn and their filters' passes (none when the pictures are not drawn). */
	if (gpu->draw_mode != PAINT_DRAW_NONE && gpu->draw_mode != PAINT_DRAW_RECTS) {
		for (index = 0; index < gpu->jobs.count; index++) {
			job = wb_vector_at(&gpu->jobs, index);
			if (job->cached)
				continue;

			/* A group's picture, drawn in one pass and one more after each blend inside it that reads it. */
			if (!job->backdrop) {
				blends = 0;
				for (at = 0; at < job->commands.count; at++) {
					command = wb_vector_at(&job->commands, at);
					if (command->kind == GPU_COMMAND_BLEND)
						blends++;
				}
				passes += blends + 1;
				pixels += (blends + 1) * (int64_t)job->width * (int64_t)job->height;
			}

			/* Each pass of its filters. */
			for (at = 0; at < job->stages.count; at++) {
				stage = wb_vector_at(&job->stages, at);
				passes++;
				pixels += (int64_t)stage->width * (int64_t)stage->height;
			}
		}
	}

	/* The frame's passes and render areas. */
	gpu->diagnose->passes = passes;
	wb_stats_add(diagnose_passes[scrolled], passes);
	wb_stats_add(diagnose_render[scrolled], pixels);
}

/*
 * Compares the frame staged now with the one submitted before it and counts
 * the damage: the pixels of the box round its rectangles (what a drawing of
 * only the damage would fill), or why it was the whole target.
 */
static void
diagnose_damage(
	struct paint_gpu *gpu,
	const struct paint_scroll *scroll,
	VkExtent2D extent,
	uint32_t canvas)
{
	const struct paint_gpu_command *command;
	struct paint_damage_tracker *tracker;
	struct paint_damage_state state;
	struct paint_damage damage;
	int64_t started;
	int bounds[4];
	int listed;
	int index;
	size_t at;

	/* What of the frame decides whether it can be compared. */
	started = wb_stats_now_us();
	memset(&state, 0, sizeof(state));
	state.width = (int)extent.width;
	state.height = (int)extent.height;
	state.atlas_generation = gpu->atlas_generation;
	state.canvas = canvas;
	state.scroll_y = scroll->scroll_y;
	state.pin_scroll = scroll->pin_scroll;
	state.roll_y = scroll->roll_y;
	state.roll_set = scroll->roll_set;
	state.dropped = gpu->dropped != 0U;
	state.turned = gpu->turned;
	for (at = 0; at < gpu->commands.count; at++) {
		command = wb_vector_at(&gpu->commands, at);
		if (command->kind == GPU_COMMAND_HOLE)
			state.video = 1;
		if (command->kind == GPU_COMMAND_BACKDROP || command->kind == GPU_COMMAND_BLEND)
			state.split = 1;
	}

	/* The frame's list and its damage. */
	tracker = &gpu->diagnose->damage;
	listed = paint_damage_start(tracker, &state);
	if (listed)
		paint_damage_list(gpu, tracker);
	paint_damage_finish(tracker, &damage);
	wb_stats_add(WB_STAT_GPU_DAMAGE_US, wb_stats_now_us() - started);

	/* A whole frame by its reason. */
	if (damage.full) {
		wb_stats_add(WB_STAT_GPU_DAMAGE_FULL_COUNT, 1);
		wb_stats_add(diagnose_reasons[damage.reason - 1], 1);
		return;
	}

	/* A part: the box round its rectangles. */
	wb_stats_add(WB_STAT_GPU_DAMAGE_PART_COUNT, 1);
	if (damage.count == 0)
		return;
	memcpy(bounds, damage.rects[0], sizeof(bounds));
	for (index = 1; index < damage.count; index++) {
		if (damage.rects[index][0] < bounds[0])
			bounds[0] = damage.rects[index][0];
		if (damage.rects[index][1] < bounds[1])
			bounds[1] = damage.rects[index][1];
		if (damage.rects[index][2] > bounds[2])
			bounds[2] = damage.rects[index][2];
		if (damage.rects[index][3] > bounds[3])
			bounds[3] = damage.rects[index][3];
	}
	wb_stats_add(WB_STAT_GPU_DAMAGE_PART_PIXELS, (int64_t)(bounds[2] - bounds[0]) * (int64_t)(bounds[3] - bounds[1]));
}

/* Makes the check's passes, image and buffers for an extent (those of another extent go first). */
static VkResult
diagnose_check_make(
	struct paint_gpu *gpu,
	VkExtent2D extent)
{
	struct paint_diagnose *diagnose;
	VkResult error;
	int which;

	/* Already made for this extent. */
	diagnose = gpu->diagnose;
	if (diagnose->image != VK_NULL_HANDLE && diagnose->extent.width == extent.width && diagnose->extent.height == extent.height)
		return VK_SUCCESS;
	diagnose_check_free(gpu);

	/* The passes, which end with the image a copy's source (compatible with the renderer's, so its pipelines draw in them). */
	error = paint_gpu_pass_make(gpu, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, &diagnose->clear_pass);
	if (error != VK_SUCCESS)
		return error;
	error = paint_gpu_pass_make(gpu, VK_ATTACHMENT_LOAD_OP_LOAD, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, &diagnose->load_pass);
	if (error != VK_SUCCESS)
		return error;

	/* The image and its framebuffer. */
	error = diagnose_check_image(gpu, extent);
	if (error != VK_SUCCESS)
		return error;

	/* A buffer for each drawing. */
	for (which = 0; which < 2; which++) {
		error = diagnose_check_buffer(gpu, extent, which);
		if (error != VK_SUCCESS)
			return error;
	}

	/* Succeeded: the check can run at this extent. */
	diagnose->extent = extent;
	return VK_SUCCESS;
}

/* Makes the check's image, its view and its framebuffer. */
static VkResult
diagnose_check_image(
	struct paint_gpu *gpu,
	VkExtent2D extent)
{
	struct paint_diagnose *diagnose;
	VkImageCreateInfo image;
	VkMemoryRequirements requirements;
	VkImageViewCreateInfo view;
	VkFramebufferCreateInfo framebuffer;
	const char *operation;
	VkResult error;

	/* The image, of the target's format. */
	diagnose = gpu->diagnose;
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = gpu->format;
	image.extent.width = extent.width;
	image.extent.height = extent.height;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_OPTIMAL;
	image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	error = vkCreateImage(gpu->device, &image, NULL, &diagnose->image);
	if (error != VK_SUCCESS)
		return error;

	/* Its memory. */
	vkGetImageMemoryRequirements(gpu->device, diagnose->image, &requirements);
	error = paint_gpu_memory(gpu->physical, gpu->device, &requirements, 0U, &diagnose->memory, &operation);
	if (error != VK_SUCCESS)
		return error;
	diagnose->memory_bytes = (size_t)requirements.size;
	error = vkBindImageMemory(gpu->device, diagnose->image, diagnose->memory, 0U);
	if (error != VK_SUCCESS)
		return error;

	/* The view and the framebuffer. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = diagnose->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = gpu->format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	error = vkCreateImageView(gpu->device, &view, NULL, &diagnose->view);
	if (error != VK_SUCCESS)
		return error;
	memset(&framebuffer, 0, sizeof(framebuffer));
	framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebuffer.renderPass = diagnose->clear_pass;
	framebuffer.attachmentCount = 1U;
	framebuffer.pAttachments = &diagnose->view;
	framebuffer.width = extent.width;
	framebuffer.height = extent.height;
	framebuffer.layers = 1U;
	error = vkCreateFramebuffer(gpu->device, &framebuffer, NULL, &diagnose->framebuffer);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the image can be drawn into. */
	return VK_SUCCESS;
}

/* Makes one of the check's buffers, mapped for good: four bytes a pixel, rows packed. */
static VkResult
diagnose_check_buffer(
	struct paint_gpu *gpu,
	VkExtent2D extent,
	int which)
{
	struct paint_diagnose *diagnose;
	VkBufferCreateInfo buffer;
	VkMemoryRequirements requirements;
	const char *operation;
	void *map;
	VkResult error;

	/* The buffer. */
	diagnose = gpu->diagnose;
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = (VkDeviceSize)extent.width * (VkDeviceSize)extent.height * 4U;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	error = vkCreateBuffer(gpu->device, &buffer, NULL, &diagnose->buffer[which]);
	if (error != VK_SUCCESS)
		return error;

	/* Its memory, which the host reads. */
	vkGetBufferMemoryRequirements(gpu->device, diagnose->buffer[which], &requirements);
	error = paint_gpu_memory(gpu->physical, gpu->device, &requirements,
				 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
				 &diagnose->buffer_memory[which], &operation);
	if (error != VK_SUCCESS)
		return error;
	diagnose->buffer_bytes[which] = (size_t)requirements.size;
	error = vkBindBufferMemory(gpu->device, diagnose->buffer[which], diagnose->buffer_memory[which], 0U);
	if (error != VK_SUCCESS)
		return error;
	error = vkMapMemory(gpu->device, diagnose->buffer_memory[which], 0U, VK_WHOLE_SIZE, 0U, &map);
	if (error != VK_SUCCESS)
		return error;
	diagnose->map[which] = map;

	/* Succeeded: the buffer takes a copy. */
	return VK_SUCCESS;
}

/* Releases the check's objects (the device is idle, or the last frame that used them has finished). */
static void
diagnose_check_free(
	struct paint_gpu *gpu)
{
	struct paint_diagnose *diagnose;
	int which;

	/* Each buffer and its memory. */
	diagnose = gpu->diagnose;
	for (which = 0; which < 2; which++) {
		if (diagnose->buffer[which] != VK_NULL_HANDLE)
			vkDestroyBuffer(gpu->device, diagnose->buffer[which], NULL);
		if (diagnose->buffer_memory[which] != VK_NULL_HANDLE) {
			vkFreeMemory(gpu->device, diagnose->buffer_memory[which], NULL);
			wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)diagnose->buffer_bytes[which]);
		}
		diagnose->buffer[which] = VK_NULL_HANDLE;
		diagnose->buffer_memory[which] = VK_NULL_HANDLE;
		diagnose->buffer_bytes[which] = 0;
		diagnose->map[which] = NULL;
	}

	/* The framebuffer, the view, the image and its memory, and the passes. */
	if (diagnose->framebuffer != VK_NULL_HANDLE)
		vkDestroyFramebuffer(gpu->device, diagnose->framebuffer, NULL);
	if (diagnose->view != VK_NULL_HANDLE)
		vkDestroyImageView(gpu->device, diagnose->view, NULL);
	if (diagnose->image != VK_NULL_HANDLE)
		vkDestroyImage(gpu->device, diagnose->image, NULL);
	if (diagnose->memory != VK_NULL_HANDLE) {
		vkFreeMemory(gpu->device, diagnose->memory, NULL);
		wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)diagnose->memory_bytes);
	}
	if (diagnose->clear_pass != VK_NULL_HANDLE)
		vkDestroyRenderPass(gpu->device, diagnose->clear_pass, NULL);
	if (diagnose->load_pass != VK_NULL_HANDLE)
		vkDestroyRenderPass(gpu->device, diagnose->load_pass, NULL);
	diagnose->framebuffer = VK_NULL_HANDLE;
	diagnose->view = VK_NULL_HANDLE;
	diagnose->image = VK_NULL_HANDLE;
	diagnose->memory = VK_NULL_HANDLE;
	diagnose->memory_bytes = 0;
	diagnose->clear_pass = VK_NULL_HANDLE;
	diagnose->load_pass = VK_NULL_HANDLE;
}

/*
 * Records the copy of a drawing in a layout into one of the check's buffers,
 * which the host reads; the image is left in the layout it was in.
 */
static void
diagnose_check_copy(
	struct paint_gpu *gpu,
	VkCommandBuffer commands,
	VkImage image,
	VkImageLayout layout,
	VkExtent2D extent,
	int which)
{
	VkImageMemoryBarrier barrier;
	VkBufferMemoryBarrier host;
	VkBufferImageCopy region;

	/* The drawing is done, and the image a copy's source. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.oldLayout = layout;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);

	/* The copy. */
	memset(&region, 0, sizeof(region));
	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.layerCount = 1U;
	region.imageExtent.width = extent.width;
	region.imageExtent.height = extent.height;
	region.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, gpu->diagnose->buffer[which], 1U, &region);

	/* The image back in the layout it was in, and the buffer visible to the host. */
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.dstAccessMask = 0U;
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.newLayout = layout;
	memset(&host, 0, sizeof(host));
	host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	host.buffer = gpu->diagnose->buffer[which];
	host.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0U, 0U, NULL, 1U, &host, 1U, &barrier);
}

/* Compares the two copies and writes how many pixels differ, and where the first is, when any does. */
static void
diagnose_check_compare(
	struct paint_diagnose *diagnose)
{
	const uint32_t *first;
	const uint32_t *second;
	size_t count;
	size_t index;
	size_t differ;
	size_t place;

	/* Each pixel of the two. */
	first = diagnose->map[0];
	second = diagnose->map[1];
	count = (size_t)diagnose->extent.width * (size_t)diagnose->extent.height;
	differ = 0;
	place = 0;
	for (index = 0; index < count; index++) {
		if (first[index] == second[index])
			continue;
		if (differ == 0)
			place = index;
		differ++;
	}

	/* The frame is counted, and a difference said. */
	diagnose->frames++;
	if (differ == 0)
		return;
	diagnose->bad_frames++;
	fprintf(stderr, "browser: gpu check: frame %lu differs in %lu pixels, the first at %lu,%lu\n",
		diagnose->frames, (unsigned long)differ,
		(unsigned long)(place % diagnose->extent.width), (unsigned long)(place / diagnose->extent.width));
}
