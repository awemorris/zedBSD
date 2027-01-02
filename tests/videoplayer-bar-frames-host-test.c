/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks Video Player's vp_frame_due() rule cut out of main.c over 12 seconds
 * of virtual time at 59.94 pictures per second with a 10 ms maximum loop wait
 * and a control bar shown for the first 3 seconds (full screen), or for all
 * 12 seconds (a window, where it stands).  Also verifies that the legacy
 * rule (drawing on every wakeup for bar_until + 3 s) fails the same
 * criteria.
 *
 * Then plays the same 12 seconds through vp_draw_gpu() (cut out of main.c)
 * over present.c's vp_present_frame(), with a Vulkan that only records, and
 * counts how often the bar is drawn and how many rows of the overlay are
 * copied: with a picture the GPU holds, the bar's rows alone, twice a
 * second; with a picture the CPU scales, the whole window for each picture.
 */

#include "userland/desktop/videoplayer/videoplayer.h"

#include <keiland/keiland.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The cut-out functions of main.c, declared as main.c declares them. */
struct vp_player;
static void vp_draw_gpu(struct vp_player *player, uint64_t now_us, int overlay_dirty);
static int vp_bar_docked(struct vp_player *player);
static uint64_t vp_bar_step(struct vp_player *player);
static uint32_t vp_bar_top(struct vp_player *player);
static int vp_bar_visible(struct vp_player *player, uint64_t now_us);
static int vp_frame_due(int dirty, int playing, int bar, int overlay_shown, uint64_t overlay_us, uint64_t now_us, uint64_t step_us);

/* The functions of main.c they call, which the test plays. */
static void vp_reap(struct vp_player *player, int all);
static int vp_fit(struct vp_player *player, struct app_frame *picture, int *x, int *y, int *width, int *height);
static void vp_draw_picture(struct vp_player *player);
static void vp_draw_bar(struct vp_player *player, uint64_t now_us);

#include "vp-frame-due.inc"

/* Virtual playback parameters: 12 seconds at 60000/1001 fps and 10 ms max loop wait. */
#define SIM_SECONDS		12U
#define SIM_RUN_US		12000000ULL
#define SIM_START_US		1000000ULL
#define SIM_LOOP_MAX_US		10000ULL
#define SIM_PICTURE_NUM_US	1001000ULL
#define SIM_PICTURE_DEN		60ULL

/* Acceptance bounds for frames emitted without a new picture. */
#define SIM_MAX_BAR_PER_SEC	4U
#define SIM_MAX_DOCKED_PER_SEC	2U
#define SIM_MIN_PICTURES	718U

/*
 * The window of the drawn frames: its width, and the height that holds a
 * 960x540 picture with the bar below it (the bar's first row is 540).
 */
#define SIM_WIDTH		64U
#define SIM_HEIGHT		596U
#define SIM_BAR_ROWS		56U

/*
 * The bar's draws of 12 seconds at one each 500 ms: the first frame and one
 * each step, which may come up to a picture's time late.
 */
#define SIM_MIN_BAR_DRAWS	23U
#define SIM_MAX_BAR_DRAWS	25U

/* A byte no draw writes, laid in the overlay's image to see which rows are copied. */
#define SIM_UNCOPIED		0xabU

/*
 * Counts collected during one 12-second virtual playback run.
 */
struct sim_result {
	unsigned frames;
	unsigned pictures;
	unsigned bar_repeats[SIM_SECONDS];
	unsigned bar_repeats_total;
	unsigned hide_repeats;
	unsigned after_repeats;
};

/*
 * What the fake Vulkan and the stubs of one drawn run saw: the bar's draws
 * (in all and in each second), the picture's draws, the rows copied into
 * the overlay's image, and the last overlay quad's scissor.
 */
struct sim_drawn {
	uint64_t now_us;
	int fullscreen;
	int gpu;
	unsigned bar_draws;
	unsigned bar_per_second[SIM_SECONDS];
	unsigned picture_draws;
	unsigned rows_copied;
	unsigned frames;
	unsigned overlay_quads;
	int bound_overlay;
	VkRect2D scissor;
	VkRect2D overlay_scissor;
};

/* The run being drawn. */
static struct sim_drawn sim_drawn;

static void run_simulation(int use_legacy, uint64_t bar_offset_us, int docked, struct sim_result *result);
static int judge_simulation(const struct sim_result *result);
static int judge_docked(const struct sim_result *result);
static void sim_present_make(struct vp_player *player, unsigned char **image);
static unsigned sim_present(struct vp_player *player, int dirty);
static int check_drawn_window(void);
static int check_drawn_cpu(void);
static int check_present_band(void);
static void print_simulation(const char *name, const struct sim_result *result, int passed);
static int check_unit_cases(void);

/*
 * Runs the virtual-time simulations and unit checks for vp_frame_due().
 */
int
main(void)
{
	struct sim_result fixed_start;
	struct sim_result fixed_offset;
	struct sim_result legacy_start;
	struct sim_result docked;
	int docked_ok;
	int window_ok;
	int cpu_ok;
	int band_ok;
	int fixed_start_ok;
	int fixed_offset_ok;
	int legacy_ok;
	int units_ok;
	int failed;

	/* Run the fixed rule with the bar shown from the start for 3 seconds. */
	run_simulation(0, 0ULL, 0, &fixed_start);
	fixed_start_ok = judge_simulation(&fixed_start);
	print_simulation("fixed-start", &fixed_start, fixed_start_ok);

	/* Run the fixed rule with the bar triggered between pictures so bar steps fire on wakeups. */
	run_simulation(0, 5000ULL, 0, &fixed_offset);
	fixed_offset_ok = judge_simulation(&fixed_offset);
	if (fixed_offset.bar_repeats_total == 0U)
		fixed_offset_ok = 0;

	/* Print the offset-bar summary line. */
	print_simulation("fixed-offset", &fixed_offset, fixed_offset_ok);

	/* Run the rule with the bar that stands in a window: there all 12 seconds, drawn again every 500 ms. */
	run_simulation(0, 5000ULL, 1, &docked);
	docked_ok = judge_docked(&docked);
	print_simulation("docked", &docked, docked_ok);

	/* Run the legacy rule through the same simulation and confirm it fails. */
	run_simulation(1, 0ULL, 0, &legacy_start);
	legacy_ok = judge_simulation(&legacy_start);
	print_simulation("legacy-start", &legacy_start, legacy_ok);

	/* Exercise direct boundary cases of vp_frame_due(). */
	units_ok = check_unit_cases();

	/* Draw the frames of a window, of one whose pictures the CPU scales, and the presenter's band. */
	window_ok = check_drawn_window();
	cpu_ok = check_drawn_cpu();
	band_ok = check_present_band();

	/* Fail if either fixed simulation failed, the legacy rule passed, or a unit check failed. */
	failed = 0;
	if (!fixed_start_ok) {
		failed = 1;
	} else if (!fixed_offset_ok) {
		failed = 1;
	} else if (legacy_ok) {
		failed = 1;
	} else if (!units_ok) {
		failed = 1;
	} else if (!docked_ok) {
		failed = 1;
	} else if (!window_ok || !cpu_ok || !band_ok) {
		failed = 1;
	}

	/* Report failure when any check did not match expectations. */
	if (failed) {
		printf("videoplayer-bar-frames-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: all virtual-time and boundary checks passed. */
	printf("videoplayer-bar-frames-host-test: PASS\n");
	return 0;
}

/* Simulates 12 seconds of 59.94 fps playback with at most a 10 ms loop wait. */
static void
run_simulation(
	int use_legacy,
	uint64_t bar_offset_us,
	int docked,
	struct sim_result *result)
{
	uint64_t step_us;
	uint64_t now_us;
	uint64_t end_us;
	uint64_t bar_start_us;
	uint64_t bar_until_us;
	uint64_t picture_index;
	uint64_t next_picture_us;
	uint64_t next_event_us;
	uint64_t remain_us;
	uint64_t wait_us;
	uint64_t overlay_us;
	unsigned second;
	int bar_triggered;
	int bar_shown;
	int dirty;
	int overlay_dirty;
	int has_picture;
	int bar;
	int frame_due;
	int overlay_step;

	/* Initialize the virtual clock, bar window, and first picture time. */
	memset(result, 0, sizeof(*result));
	now_us = SIM_START_US;
	end_us = SIM_START_US + SIM_RUN_US;
	bar_start_us = SIM_START_US + bar_offset_us;
	bar_until_us = bar_start_us + VP_BAR_US;
	picture_index = 0ULL;
	next_picture_us = SIM_START_US;
	overlay_us = SIM_START_US;
	bar_triggered = 0;
	bar_shown = 0;
	dirty = 1;
	overlay_dirty = 1;

	/* A bar that stands is drawn again at its own step. */
	step_us = VP_BAR_STEP_US;
	if (docked)
		step_us = VP_BAR_DOCK_STEP_US;

	/* Advance the virtual event loop across the full 12-second run. */
	while (now_us < end_us) {
		/* Trigger the bar on a simulated pointer move when offset from start. */
		if (bar_offset_us != 0ULL && !bar_triggered && now_us >= bar_start_us) {
			bar_triggered = 1;
			dirty = 1;
			overlay_dirty = 1;
		}

		/* Take the next video picture once its presentation time arrives. */
		has_picture = 0;
		if (now_us >= next_picture_us) {
			has_picture = 1;
			dirty = 1;
			picture_index++;
			next_picture_us = SIM_START_US + picture_index * SIM_PICTURE_NUM_US / SIM_PICTURE_DEN;
		}

		/* Determine whether the control bar is currently visible. */
		bar = 0;
		if (now_us >= bar_start_us && now_us <= bar_until_us)
			bar = 1;
		if (docked)
			bar = 1;

		/* Decide whether this loop turn emits a frame under the selected rule. */
		if (use_legacy) {
			frame_due = 0;
			if (dirty) {
				frame_due = 1;
			} else if (now_us >= bar_start_us && now_us <= bar_until_us + VP_BAR_US) {
				frame_due = 1;
			}
		} else {
			frame_due = vp_frame_due(dirty, 1, bar, bar_shown, overlay_us, now_us, step_us);
		}

		/* Account for the emitted frame and update overlay state as vp_draw_gpu does. */
		if (frame_due) {
			/* Count every emitted frame and classify whether it carried a new picture. */
			result->frames++;
			if (has_picture) {
				result->pictures++;
			} else if (bar) {
				/* Clamp the per-second bucket index to the array bounds. */
				second = 0U;
				if (now_us >= bar_start_us)
					second = (unsigned)((now_us - bar_start_us) / 1000000ULL);
				if (second >= SIM_SECONDS)
					second = SIM_SECONDS - 1U;

				/* Record a repeat frame emitted while the bar was visible. */
				result->bar_repeats[second]++;
				result->bar_repeats_total++;
			} else if (bar_shown) {
				result->hide_repeats++;
			} else {
				result->after_repeats++;
			}

			/* Check whether a bar step interval has elapsed since the last overlay draw. */
			overlay_step = 0;
			if (now_us >= overlay_us && now_us - overlay_us >= step_us)
				overlay_step = 1;

			/* Refresh the bar timestamp whenever the overlay is redrawn. */
			if (bar && (overlay_dirty || !bar_shown || overlay_step))
				overlay_us = now_us;

			/* Record whether the presented frame carried the bar and clear dirty flags. */
			bar_shown = bar;
			dirty = 0;
			overlay_dirty = 0;
		}

		/* Pick the next known event time for vp_wait's bounded sleep. */
		next_event_us = next_picture_us;
		if (bar_offset_us != 0ULL && !bar_triggered && bar_start_us < next_event_us)
			next_event_us = bar_start_us;

		/* Sleep up to 10 ms, truncated to whole milliseconds as vp_wait does. */
		wait_us = SIM_LOOP_MAX_US;
		if (next_event_us > now_us) {
			/* Cap the sleep at the time remaining until the next picture or bar event. */
			remain_us = next_event_us - now_us;
			if (remain_us < wait_us) {
				/* Truncate multi-millisecond waits to whole milliseconds, else wake at the event. */
				if (remain_us >= 1000ULL) {
					wait_us = (remain_us / 1000ULL) * 1000ULL;
				} else {
					wait_us = remain_us;
				}
			}
		} else {
			wait_us = 1000ULL;
		}

		/* Advance the virtual clock to the next wakeup. */
		now_us += wait_us;
	}
}

/* Judges whether a simulation run met the bar-repeat and picture bounds. */
static int
judge_simulation(
	const struct sim_result *result)
{
	unsigned sec;

	/* Reject runs that missed pictures. */
	if (result->pictures < SIM_MIN_PICTURES)
		return 0;

	/* Reject runs that emitted more than 4 repeat frames in any second while the bar showed. */
	for (sec = 0U; sec < SIM_SECONDS; sec++) {
		if (result->bar_repeats[sec] > SIM_MAX_BAR_PER_SEC)
			return 0;
	}

	/* Require exactly one repeat frame when the bar disappears. */
	if (result->hide_repeats != 1U)
		return 0;

	/* Require zero repeat frames once the bar has hidden. */
	if (result->after_repeats != 0U)
		return 0;

	/* Succeeded: all repeat-frame bounds held. */
	return 1;
}

/* Judges a run with the bar that stands: every picture, two bar frames a second at most, and never hidden. */
static int
judge_docked(
	const struct sim_result *result)
{
	unsigned sec;

	/* Reject runs that missed pictures. */
	if (result->pictures < SIM_MIN_PICTURES)
		return 0;

	/* Reject runs that emitted more than 2 repeat frames in any second. */
	for (sec = 0U; sec < SIM_SECONDS; sec++) {
		if (result->bar_repeats[sec] > SIM_MAX_DOCKED_PER_SEC)
			return 0;
	}

	/* A bar that stands never hides, so no frame only clears it. */
	if (result->hide_repeats != 0U || result->after_repeats != 0U)
		return 0;

	/* Succeeded: all repeat-frame bounds held. */
	return 1;
}

/* Makes a player and a presenter of the test's window, with an overlay image to copy into and one imported picture image. */
static void
sim_present_make(
	struct vp_player *player,
	unsigned char **image)
{
	static struct vp_present_target target;
	static float corners[3U * 6U * 4U];
	static uint32_t pixels[SIM_WIDTH * SIM_HEIGHT];

	/* The player, in a window at 100 %. */
	memset(player, 0, sizeof(*player));
	player->pixels = pixels;
	player->width = SIM_WIDTH;
	player->height = SIM_HEIGHT;
	player->logical_width = SIM_WIDTH;
	player->logical_height = SIM_HEIGHT;
	player->scale = KL_SCALE_BASE;
	player->present_open = 1;

	/* The presenter, its overlay image not yet written. */
	*image = malloc((size_t)SIM_WIDTH * SIM_HEIGHT * 4U);
	player->present.extent.width = SIM_WIDTH;
	player->present.extent.height = SIM_HEIGHT;
	player->present.overlay_map = *image;
	player->present.overlay_pitch = (size_t)SIM_WIDTH * 4U;
	player->present.overlay_valid_top = SIM_HEIGHT;
	player->present.targets = &target;
	player->present.vertex_map = corners;
	player->present.picture_pipeline = (VkPipeline)(uintptr_t)1U;
	player->present.overlay_pipeline = (VkPipeline)(uintptr_t)2U;
	player->present.imports_supported = 1;
	player->present.identity = 1U;
	player->present.imports[0].set = (VkDescriptorSet)(uintptr_t)1U;
}

/* Draws one frame with vp_draw_gpu and counts the overlay rows it copied. */
static unsigned
sim_present(
	struct vp_player *player,
	int dirty)
{
	unsigned char *row;
	uint32_t y;
	unsigned rows;

	/* Every row of the image starts as one no copy leaves. */
	memset(player->present.overlay_map, (int)SIM_UNCOPIED, (size_t)SIM_WIDTH * SIM_HEIGHT * 4U);

	/* The frame. */
	sim_drawn.frames++;
	vp_draw_gpu(player, sim_drawn.now_us, dirty);

	/* The rows that changed are those copied. */
	rows = 0U;
	for (y = 0U; y < SIM_HEIGHT; y++) {
		row = player->present.overlay_map + (size_t)y * player->present.overlay_pitch;
		if (row[0] != SIM_UNCOPIED)
			rows++;
	}
	sim_drawn.rows_copied += rows;
	return rows;
}

/*
 * Plays 12 seconds in a window, the pictures held by the GPU and the pointer
 * moved once at the start: the bar is drawn twice a second, and only its
 * rows are copied.
 */
static int
check_drawn_window(void)
{
	static struct vp_player player;
	unsigned char *image;
	struct app_frame *picture;
	uint64_t next_picture_us;
	uint64_t picture_index;
	unsigned second;
	unsigned pictures;
	int has_picture;
	int overlay_dirty;
	int bar;
	int due;
	int good;

	/* The window, playing, with a picture the GPU holds. */
	memset(&sim_drawn, 0, sizeof(sim_drawn));
	sim_drawn.gpu = 1;
	sim_present_make(&player, &image);
	picture = (struct app_frame *)(uintptr_t)1U;
	player.picture = picture;
	player.media.state = VP_PLAYING;
	player.bar_until = SIM_START_US + VP_BAR_US;
	player.dirty = 1;
	next_picture_us = SIM_START_US;
	picture_index = 0ULL;
	pictures = 0U;

	/* Each millisecond of the run, as the loop would decide it. */
	for (sim_drawn.now_us = SIM_START_US;
	     sim_drawn.now_us < SIM_START_US + SIM_RUN_US;
	     sim_drawn.now_us += 1000ULL) {
		has_picture = 0;
		overlay_dirty = player.dirty;
		if (sim_drawn.now_us >= next_picture_us) {
			has_picture = 1;
			pictures++;
			player.dirty = 1;
			picture_index++;
			next_picture_us = SIM_START_US + picture_index * SIM_PICTURE_NUM_US / SIM_PICTURE_DEN;
		}

		/* The frame, when one is due. */
		bar = vp_bar_visible(&player, sim_drawn.now_us);
		due = vp_frame_due(player.dirty, 1, bar, player.bar_shown, player.overlay_us, sim_drawn.now_us, vp_bar_step(&player));
		if (!due && !has_picture)
			continue;
		player.dirty = 0;
		(void)sim_present(&player, overlay_dirty);
	}

	/* The bar drawn at its step, and nothing but its rows copied, each time it was drawn. */
	good = 1;
	if (pictures < SIM_MIN_PICTURES)
		good = 0;
	if (sim_drawn.bar_draws < SIM_MIN_BAR_DRAWS || sim_drawn.bar_draws > SIM_MAX_BAR_DRAWS)
		good = 0;
	for (second = 0U; second < SIM_SECONDS; second++) {
		if (sim_drawn.bar_per_second[second] > SIM_MAX_DOCKED_PER_SEC)
			good = 0;
	}
	if (sim_drawn.rows_copied != sim_drawn.bar_draws * SIM_BAR_ROWS)
		good = 0;
	if (sim_drawn.picture_draws != 0U)
		good = 0;

	/* Every frame shows the bar's quad, cut to its rows. */
	if (sim_drawn.overlay_quads != sim_drawn.frames)
		good = 0;
	if (sim_drawn.overlay_scissor.offset.y != (int32_t)(SIM_HEIGHT - SIM_BAR_ROWS) || sim_drawn.overlay_scissor.extent.height != SIM_BAR_ROWS)
		good = 0;
	printf("drawn-window: frames=%u pictures=%u bar_draws=%u rows_copied=%u picture_draws=%u judge=%s\n",
	    sim_drawn.frames, pictures, sim_drawn.bar_draws, sim_drawn.rows_copied, sim_drawn.picture_draws, good ? "PASS" : "FAIL");
	free(image);
	return good;
}

/* Pictures the CPU scales: each one draws the picture and the bar, and the whole window is copied. */
static int
check_drawn_cpu(void)
{
	static struct vp_player player;
	unsigned char *image;
	unsigned frame;
	int good;

	/* The window, playing, with a picture the CPU scales. */
	memset(&sim_drawn, 0, sizeof(sim_drawn));
	sim_present_make(&player, &image);
	player.picture = (struct app_frame *)(uintptr_t)1U;
	player.media.state = VP_PLAYING;

	/* Ten pictures, one each 16 ms. */
	for (frame = 0U; frame < 10U; frame++) {
		sim_drawn.now_us = SIM_START_US + (uint64_t)frame * 16000ULL;
		(void)sim_present(&player, 0);
	}

	/* Each drew the whole window and copied it. */
	good = 1;
	if (sim_drawn.picture_draws != 10U || sim_drawn.bar_draws != 10U)
		good = 0;
	if (sim_drawn.rows_copied != 10U * SIM_HEIGHT)
		good = 0;
	if (sim_drawn.overlay_scissor.offset.y != 0 || sim_drawn.overlay_scissor.extent.height != SIM_HEIGHT)
		good = 0;
	printf("drawn-cpu: bar_draws=%u picture_draws=%u rows_copied=%u judge=%s\n",
	    sim_drawn.bar_draws, sim_drawn.picture_draws, sim_drawn.rows_copied, good ? "PASS" : "FAIL");
	free(image);
	return good;
}

/*
 * The presenter's band: a band the image does not hold all of is copied
 * though nothing changed, a smaller one is not, and a band below the image
 * draws no overlay.
 */
static int
check_present_band(void)
{
	static struct vp_player player;
	unsigned char *image;
	uint32_t *pixels;
	unsigned quads;
	unsigned rows;
	uint32_t row;
	size_t step;
	int good;
	struct {
		uint32_t top;
		int changed;
		unsigned rows;
	} steps[] = {
		{ 540U, 0, 56U },	/* a new image holds nothing: the band */
		{ 540U, 0, 0U },	/* held already */
		{ 560U, 0, 0U },	/* a part of what is held */
		{ 500U, 0, 96U },	/* more than is held: copied though unchanged */
		{ 540U, 1, 56U },	/* changed: the band, and the image holds that much */
		{ 500U, 0, 96U },	/* the rows above it are stale again */
		{ 0U, 0, 596U }		/* the whole window */
	};

	/* A presenter alone. */
	memset(&sim_drawn, 0, sizeof(sim_drawn));
	sim_present_make(&player, &image);
	pixels = player.pixels;
	memset(pixels, 0, (size_t)SIM_WIDTH * SIM_HEIGHT * 4U);

	/* Each step copies what it must, and draws the quad from its own row. */
	good = 1;
	for (step = 0U; step < sizeof(steps) / sizeof(steps[0]); step++) {
		memset(image, (int)SIM_UNCOPIED, (size_t)SIM_WIDTH * SIM_HEIGHT * 4U);
		quads = sim_drawn.overlay_quads;
		(void)vp_present_frame(&player.present, pixels, SIM_WIDTH, 1, steps[step].changed, steps[step].top, NULL);
		rows = 0U;
		for (row = 0U; row < SIM_HEIGHT; row++) {
			if (image[(size_t)row * SIM_WIDTH * 4U] != SIM_UNCOPIED)
				rows++;
		}
		if (rows != steps[step].rows || sim_drawn.overlay_quads != quads + 1U)
			good = 0;
		if (sim_drawn.overlay_scissor.offset.y != (int32_t)steps[step].top || sim_drawn.overlay_scissor.extent.height != SIM_HEIGHT - steps[step].top)
			good = 0;
	}

	/* A band that starts below the image draws nothing. */
	quads = sim_drawn.overlay_quads;
	(void)vp_present_frame(&player.present, pixels, SIM_WIDTH, 1, 1, SIM_HEIGHT, NULL);
	if (sim_drawn.overlay_quads != quads)
		good = 0;
	printf("present-band: judge=%s\n", good ? "PASS" : "FAIL");
	free(image);
	return good;
}

/* Prints one simulation summary line for test diagnostics. */
static void
print_simulation(
	const char *name,
	const struct sim_result *result,
	int passed)
{
	/* Print the frame counts and per-second bar repeats for the first three seconds. */
	printf("%s: frames=%u pictures=%u bar_s0=%u bar_s1=%u bar_s2=%u bar_total=%u hide=%u after=%u judge=%s\n",
	    name,
	    result->frames,
	    result->pictures,
	    result->bar_repeats[0],
	    result->bar_repeats[1],
	    result->bar_repeats[2],
	    result->bar_repeats_total,
	    result->hide_repeats,
	    result->after_repeats,
	    passed ? "PASS" : "FAIL");
}

/* Verifies direct edge cases of vp_frame_due(). */
static int
check_unit_cases(void)
{
	int due;

	/* Dirty always requests a frame even when paused and without a bar. */
	due = vp_frame_due(1, 0, 0, 0, 1000000ULL, 1000000ULL, VP_BAR_STEP_US);
	if (due != 1)
		return 0;

	/* Visible bar while playing waits until a full VP_BAR_STEP_US has elapsed. */
	due = vp_frame_due(0, 1, 1, 1, 1000000ULL, 1000000ULL + VP_BAR_STEP_US - 1ULL, VP_BAR_STEP_US);
	if (due != 0)
		return 0;

	/* Visible bar while playing requests a frame once VP_BAR_STEP_US has elapsed. */
	due = vp_frame_due(0, 1, 1, 1, 1000000ULL, 1000000ULL + VP_BAR_STEP_US, VP_BAR_STEP_US);
	if (due != 1)
		return 0;

	/* Out-of-order timestamp before overlay_us must not underflow into a redraw. */
	due = vp_frame_due(0, 1, 1, 1, 2000000ULL, 1000000ULL, VP_BAR_STEP_US);
	if (due != 0)
		return 0;

	/* Visible bar while paused or ended stays idle without dirty input. */
	due = vp_frame_due(0, 0, 1, 1, 1000000ULL, 1000000ULL + 10ULL * VP_BAR_STEP_US, VP_BAR_STEP_US);
	if (due != 0)
		return 0;

	/* Hidden bar while the previous frame showed it draws once to clear it. */
	due = vp_frame_due(0, 1, 0, 1, 1000000ULL, 4000001ULL, VP_BAR_STEP_US);
	if (due != 1)
		return 0;

	/* Hidden bar once cleared stays idle when playing without a new picture. */
	due = vp_frame_due(0, 1, 0, 0, 1000000ULL, 4010000ULL, VP_BAR_STEP_US);
	if (due != 0)
		return 0;

	/* Hidden bar once cleared stays idle when paused without dirty input. */
	due = vp_frame_due(0, 0, 0, 0, 1000000ULL, 4010000ULL, VP_BAR_STEP_US);
	if (due != 0)
		return 0;

	/* A bar that stands waits the longer step. */
	due = vp_frame_due(0, 1, 1, 1, 1000000ULL, 1000000ULL + VP_BAR_DOCK_STEP_US - 1ULL, VP_BAR_DOCK_STEP_US);
	if (due != 0)
		return 0;
	due = vp_frame_due(0, 1, 1, 1, 1000000ULL, 1000000ULL + VP_BAR_DOCK_STEP_US, VP_BAR_DOCK_STEP_US);
	if (due != 1)
		return 0;

	/* Succeeded: every boundary case returned the expected decision. */
	return 1;
}

/* The test's clock is the run's. */
uint64_t
kl_clock_us(void)
{
	return sim_drawn.now_us;
}

/* The test's window is as the run says. */
int
kl_window_fullscreen(
	const struct kl_window *window)
{
	(void)window;
	return sim_drawn.fullscreen;
}

/* One thread: no lock to take. */
void
kl_mutex_lock(
	struct kl_mutex *mutex)
{
	(void)mutex;
}

/* One thread: no lock to leave. */
void
kl_mutex_unlock(
	struct kl_mutex *mutex)
{
	(void)mutex;
}

/* The widgets are not under test. */
void
kl_ui_begin(
	struct kl_ui *ui,
	uint64_t now_us)
{
	(void)ui;
	(void)now_us;
}

/* The widgets are not under test. */
int
kl_ui_end(
	struct kl_ui *ui,
	uint64_t now_us)
{
	(void)ui;
	(void)now_us;
	return 0;
}

/* The picture is one the GPU holds when the run says so. */
int
app_frame_gpu(
	const struct app_frame *frame,
	struct media_gpu_picture *gpu)
{
	(void)frame;
	if (!sim_drawn.gpu)
		return -1;
	memset(gpu, 0, sizeof(*gpu));
	gpu->identity = 1U;
	return 0;
}

/* The picture's corners are not under test. */
void
media_frame_corners(
	const struct media_gpu_picture *picture,
	float places[4][2])
{
	(void)picture;
	memset(places, 0, 4U * sizeof(places[0]));
}

/* The log is not under test. */
void
vp_log(
	const char *format,
	...)
{
	(void)format;
}

/* No picture is retired. */
static void
vp_reap(
	struct vp_player *player,
	int all)
{
	(void)player;
	(void)all;
}

/* The picture fills the window above the bar. */
static int
vp_fit(
	struct vp_player *player,
	struct app_frame *picture,
	int *x,
	int *y,
	int *width,
	int *height)
{
	(void)player;
	(void)picture;
	*x = 0;
	*y = 0;
	*width = (int)SIM_WIDTH;
	*height = (int)(SIM_HEIGHT - SIM_BAR_ROWS);
	return 1;
}

/* The picture the CPU scales fills the whole frame. */
static void
vp_draw_picture(
	struct vp_player *player)
{
	sim_drawn.picture_draws++;
	memset(player->pixels, 0, (size_t)SIM_WIDTH * SIM_HEIGHT * 4U);
}

/* The bar is counted, not drawn. */
static void
vp_draw_bar(
	struct vp_player *player,
	uint64_t now_us)
{
	unsigned second;
	int visible;

	visible = vp_bar_visible(player, now_us);
	if (!visible)
		return;
	sim_drawn.bar_draws++;
	second = (unsigned)((now_us - SIM_START_US) / 1000000ULL);
	if (second < SIM_SECONDS)
		sim_drawn.bar_per_second[second]++;
}

/* The Vulkan that only records: every call succeeds, and the scissor, the pipeline bound and the overlay's quads are kept. */
VkResult
vkWaitForFences(VkDevice device, uint32_t count, const VkFence *fences, VkBool32 all, uint64_t timeout)
{
	(void)device;
	(void)count;
	(void)fences;
	(void)all;
	(void)timeout;
	return VK_SUCCESS;
}

VkResult
vkAcquireNextImageKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t *image)
{
	(void)device;
	(void)swapchain;
	(void)timeout;
	(void)semaphore;
	(void)fence;
	*image = 0U;
	return VK_SUCCESS;
}

VkResult
vkResetCommandBuffer(VkCommandBuffer commands, VkCommandBufferResetFlags flags)
{
	(void)commands;
	(void)flags;
	return VK_SUCCESS;
}

VkResult
vkBeginCommandBuffer(VkCommandBuffer commands, const VkCommandBufferBeginInfo *begin)
{
	(void)commands;
	(void)begin;
	return VK_SUCCESS;
}

VkResult
vkEndCommandBuffer(VkCommandBuffer commands)
{
	(void)commands;
	return VK_SUCCESS;
}

VkResult
vkResetFences(VkDevice device, uint32_t count, const VkFence *fences)
{
	(void)device;
	(void)count;
	(void)fences;
	return VK_SUCCESS;
}

VkResult
vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence)
{
	(void)queue;
	(void)count;
	(void)submits;
	(void)fence;
	return VK_SUCCESS;
}

VkResult
vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR *info)
{
	(void)queue;
	(void)info;
	return VK_SUCCESS;
}

void
vkCmdPipelineBarrier(VkCommandBuffer commands, VkPipelineStageFlags from, VkPipelineStageFlags to, VkDependencyFlags flags, uint32_t memory_count, const VkMemoryBarrier *memory, uint32_t buffer_count, const VkBufferMemoryBarrier *buffers, uint32_t image_count, const VkImageMemoryBarrier *images)
{
	(void)commands;
	(void)from;
	(void)to;
	(void)flags;
	(void)memory_count;
	(void)memory;
	(void)buffer_count;
	(void)buffers;
	(void)image_count;
	(void)images;
}

void
vkCmdBeginRenderPass(VkCommandBuffer commands, const VkRenderPassBeginInfo *begin, VkSubpassContents contents)
{
	(void)commands;
	(void)begin;
	(void)contents;
}

void
vkCmdEndRenderPass(VkCommandBuffer commands)
{
	(void)commands;
}

void
vkCmdSetViewport(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkViewport *viewports)
{
	(void)commands;
	(void)first;
	(void)count;
	(void)viewports;
}

void
vkCmdSetScissor(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkRect2D *scissors)
{
	(void)commands;
	(void)first;
	(void)count;
	sim_drawn.scissor = scissors[0];
}

void
vkCmdBindVertexBuffers(VkCommandBuffer commands, uint32_t first, uint32_t count, const VkBuffer *buffers, const VkDeviceSize *offsets)
{
	(void)commands;
	(void)first;
	(void)count;
	(void)buffers;
	(void)offsets;
}

void
vkCmdBindPipeline(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipeline pipeline)
{
	(void)commands;
	(void)point;
	sim_drawn.bound_overlay = (pipeline == (VkPipeline)(uintptr_t)2U);
}

void
vkCmdBindDescriptorSets(VkCommandBuffer commands, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t first, uint32_t count, const VkDescriptorSet *sets, uint32_t offset_count, const uint32_t *offsets)
{
	(void)commands;
	(void)point;
	(void)layout;
	(void)first;
	(void)count;
	(void)sets;
	(void)offset_count;
	(void)offsets;
}

void
vkCmdPushConstants(VkCommandBuffer commands, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset, uint32_t size, const void *values)
{
	(void)commands;
	(void)layout;
	(void)stages;
	(void)offset;
	(void)size;
	(void)values;
}

void
vkCmdDraw(VkCommandBuffer commands, uint32_t vertices, uint32_t instances, uint32_t first_vertex, uint32_t first_instance)
{
	(void)commands;
	(void)vertices;
	(void)instances;
	(void)first_vertex;
	(void)first_instance;
	if (!sim_drawn.bound_overlay)
		return;
	sim_drawn.overlay_quads++;
	sim_drawn.overlay_scissor = sim_drawn.scissor;
}

/*
 * The calls that make and free an imported picture image: linked, and never
 * reached, as the test's image is imported already.
 */
VkResult
vkCreateImage(VkDevice device, const VkImageCreateInfo *create, const VkAllocationCallbacks *allocator, VkImage *image)
{
	(void)device;
	(void)create;
	(void)allocator;
	(void)image;
	abort();
}

VkResult
vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo *allocate, const VkAllocationCallbacks *allocator, VkDeviceMemory *memory)
{
	(void)device;
	(void)allocate;
	(void)allocator;
	(void)memory;
	abort();
}

VkResult
vkBindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset)
{
	(void)device;
	(void)image;
	(void)memory;
	(void)offset;
	abort();
}

VkResult
vkCreateImageView(VkDevice device, const VkImageViewCreateInfo *create, const VkAllocationCallbacks *allocator, VkImageView *view)
{
	(void)device;
	(void)create;
	(void)allocator;
	(void)view;
	abort();
}

VkResult
vkAllocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo *allocate, VkDescriptorSet *sets)
{
	(void)device;
	(void)allocate;
	(void)sets;
	abort();
}

void
vkUpdateDescriptorSets(VkDevice device, uint32_t write_count, const VkWriteDescriptorSet *writes, uint32_t copy_count, const VkCopyDescriptorSet *copies)
{
	(void)device;
	(void)write_count;
	(void)writes;
	(void)copy_count;
	(void)copies;
	abort();
}

VkResult
vkFreeDescriptorSets(VkDevice device, VkDescriptorPool pool, uint32_t count, const VkDescriptorSet *sets)
{
	(void)device;
	(void)pool;
	(void)count;
	(void)sets;
	abort();
}

void
vkDestroyImageView(VkDevice device, VkImageView view, const VkAllocationCallbacks *allocator)
{
	(void)device;
	(void)view;
	(void)allocator;
	abort();
}

void
vkDestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks *allocator)
{
	(void)device;
	(void)image;
	(void)allocator;
	abort();
}

void
vkFreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *allocator)
{
	(void)device;
	(void)memory;
	(void)allocator;
	abort();
}
