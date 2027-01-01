/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mview program: shows a converted model in a Wayland window and lets
 * the pointer and keyboard turn, move and zoom it.
 */

#include "mview.h"

#include "userland/desktop/paths.h"

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The model shown when --model is not given. */
#define MAIN_DEFAULT_MODEL	KEILAND_DATADIR "/mview/aurora"

/* Minimum dwell per clip during sequential tour playback and crossfade length, in seconds. */
#define MAIN_TOUR_SECONDS	3.0
#define MAIN_CROSSFADE_SECONDS	0.2
#define MAIN_DT_MAX		0.1

/* How long an idle viewer waits for input before looking again, in milliseconds. */
#define MAIN_IDLE_WAIT		16

/* How long a viewer whose window is not seen waits for events, in milliseconds (the deadline is looked at after). */
#define MAIN_SUSPENDED_WAIT	1000

/* The turn of the spin demonstration, in degrees per second (one revolution in ten seconds). */
#define MAIN_SPIN_RATE		36.0

/* The most copies of the model (--copies) and submissions of a frame (--submits). */
#define MAIN_COPIES_MAX		65536U
#define MAIN_SUBMITS_MAX	4096U

/* The nearest an offscreen run looks (--zoom), in times the framed distance. */
#define MAIN_ZOOM_MAX		64U

/* The most swapchain images (--images). */
#define MAIN_IMAGES_MAX		8U

/* How many consecutive out-of-date swapchains are tolerated before giving up. */
#define MAIN_RECREATE_LIMIT	16U

/* A gap between presented frames the spin reports as a hitch (two refreshes at 60 Hz and more), and the hitches named one by one. */
#define MAIN_HITCH_MS		33.0
#define MAIN_HITCH_LINES	20U

/* The default and upper bound of the offscreen animation frame rate (--fps). */
#define MAIN_FPS_DEFAULT	60U
#define MAIN_FPS_MAX		240U

/* Set by a signal that asks a direct run to end, so the display is given back. */
static volatile sig_atomic_t main_stop;

/* The GPU's time of each stage of the frames counted (--gpu-times): clear, draw, end and their total. */
#define MAIN_GPU_STAGES		4U
struct main_gpu {
	uint32_t frames;
	double sum[MAIN_GPU_STAGES];
	double least[MAIN_GPU_STAGES];
	double most[MAIN_GPU_STAGES];
};

/* One invocation's display, model, log token and run bounds. */
struct main_options {
	const char *display;
	const char *model;
	const char *token;
	uint32_t frames;
	uint32_t timeout;

	/* Seconds of automatic turning about the vertical axis, with the frame rate measured; zero for none. */
	uint32_t spin;

	/* Nonzero for per-pixel lighting (--shading=pixel); the default lights per vertex. */
	int pixel_shading;

	/* Nonzero for a window (--windowed) instead of fullscreen, and the size it asks for (--size). */
	int windowed;
	uint32_t width;
	uint32_t height;

	/* Nonzero when --size was given (a direct run takes the display's own mode otherwise). */
	int size_set;

	/* Nonzero to draw straight to a display of the GPU, with no compositor (--direct). */
	int direct;

	/* The content the window says it shows (--content, a wp_content_type_v1 type; none by default). */
	uint32_t content;

	/* The presentation mode asked for (--present, FIFO by default). */
	VkPresentModeKHR present;

	/* How many copies of the model each frame draws (--copies, one by default; none is a direct run's, an empty pass). */
	uint32_t copies;

	/* Nonzero when each copy is its own draws (--draws=each) instead of one instanced draw a group. */
	int each_draw;

	/* How many submissions draw a frame (--submits, one by default). */
	uint32_t submits;

	/* How many frames may be in flight (--inflight, one by default). */
	uint32_t inflight;

	/* Nonzero when every triangle is culled (--cull=all), for measuring the vertex work alone. */
	int cull_all;

	/* The swapchain's image count (--images), 0 for the viewer's own choice (at least three). */
	uint32_t images;

	/*
	 * Nonzero to draw with no window (--offscreen): --frames frames of the
	 * first view at --size into the viewer's own images, timed, and the
	 * last one read back (to --shot, a PPM file, when given).
	 */
	int offscreen;
	const char *shot;

	/*
	 * How many times nearer than the framed view an offscreen run looks
	 * (--zoom, one by default), and the pixel of the framed view it looks
	 * at (--look=XxY, the centre by default; look_set says one was given).
	 */
	uint32_t zoom;
	uint32_t look_x;
	uint32_t look_y;
	int look_set;

	/* The directory an offscreen run writes every frame to (--shots), NULL for none. */
	const char *shots;

	/* Degrees the view turns about the vertical axis after each offscreen frame (--turn), and the tilt of the first view (--pitch). */
	float turn;
	float pitch;

	/* The frames an offscreen run skips (--first): it starts from the view the run drawing every frame has at that frame. */
	uint32_t first;

	/* Nonzero to colour the model without sampling any texture (--texture=off). */
	int plain;

	/* Nonzero when a frame loads the depth image (--depth=load) or the colour image (--color=load) the frame before left, instead of clearing it. */
	int depth_load;
	int color_load;

	/* Nonzero to time each stage of a frame on the GPU (--gpu-times; an offscreen or direct run with one frame in flight). */
	int gpu_times;

	/* The text the physical device's name must contain (--device), NULL for the first usable device. */
	const char *device;

	/* The animation clip name (--animate=NAME), NULL for static bind-pose rendering. */
	const char *animate;

	/* Frames per second used to map offscreen frame numbers to animation time (--fps=N, default 60). */
	uint32_t fps;
	int fps_set;
};

/* The frame-rate measurement of the spin demonstration. */
struct main_spin {
	/* When the first spinning frame was drawn, and when the latest one was presented. */
	struct timespec start;
	struct timespec last;

	/* The yaw the spin started from and the one it applied last. */
	double base_yaw;
	double applied;

	/* The frames presented after a long gap (MAIN_HITCH_MS or more, past the first two frames). */
	uint32_t hitches;

	/* Presented frames in all and in the current whole second, and that second's number. */
	uint32_t frames;
	uint32_t second_frames;
	uint32_t second;

	/* The shortest, longest and summed time between presented frames, in milliseconds. */
	double shortest;
	double longest;
	double total;

	/* Nonzero once the first spinning frame was drawn. */
	int started;
};

/* Active animation clip, tour and crossfade state shared across render loops. */
struct main_animation {
	const struct mview_rig *rig;
	uint32_t clip_index;
	int tour;
	int started;
	double clip_time;
	double fade;
	struct mview_bone_matrix *pose;
	struct mview_rig_transform *v2_pose;
	struct mview_rig_transform *v2_fade_from;
	struct mview_bone_matrix *v1_fade_from;
};

static int options_parse(int argc, char **argv, struct main_options *options);
static int option_number(const char *text, uint32_t maximum, uint32_t *number);
static int option_token(const char *token);
static int option_size(const char *text, uint32_t *width, uint32_t *height);
static int option_degrees(const char *text, double limit, float *value);
static int option_content(const char *text, uint32_t *content);
static int option_present(const char *text, VkPresentModeKHR *present);
static const char *main_present_name(VkPresentModeKHR present);
static int main_strcasecmp(const char *left, const char *right);
static int main_model_is_unlit(const struct mview_model *model);
static int main_rig_is_v2(const char *directory);
static void main_anim_select(struct main_animation *animation, uint32_t clip_index);
static void main_anim_apply_input(struct main_animation *animation, struct mview_input *input);
static void main_anim_step(struct main_animation *animation, double dt);
static int main_expired(const struct timespec *start, uint32_t timeout);
static void main_frame_log(const char *token, uint32_t frame, const struct mview_camera *camera);
static double main_seconds(const struct timespec *from, const struct timespec *to);
static void main_spin_turn(struct main_spin *spin, struct mview_camera *camera);
static int main_spin_presented(struct main_spin *spin, const char *token, uint32_t duration);
static void main_spin_resume(struct main_spin *spin, const struct timespec *suspended_at);
static void main_time_add(struct timespec *time, const struct timespec *span);
static void main_device_log(const char *token, const struct mview_renderer *renderer);
static VkResult main_offscreen(const struct main_options *options, const struct mview_model *model, struct main_animation *animation, struct mview_camera *camera, struct mview_renderer *renderer, uint32_t *completed);
static VkResult main_direct(const struct main_options *options, const struct mview_model *model, struct main_animation *animation, struct mview_camera *camera, struct mview_renderer *renderer, uint32_t *completed, const char **reason);
static void main_stop_signal(int number);
static void main_gpu_frame(const struct main_options *options, struct mview_renderer *renderer, uint32_t frame, int counted, struct main_gpu *gpu);
static void main_gpu_report(const struct main_options *options, const struct main_gpu *gpu);

/*
 * Loads the model, opens the window and renderer, and runs until quit.
 *
 * Every outcome is one machine-readable line: MVIEW DONE on a clean end,
 * MVIEW FAILED naming the operation that failed otherwise.
 */
int
main(
	int argc,
	char **argv)
{
	struct main_options options;
	struct mview_model model;
	struct mview_rig rig;
	struct main_animation animation;
	struct mview_camera camera;
	struct mview_input input;
	struct mview_window window;
	struct main_spin spin;
	struct mview_renderer renderer;
	struct timespec start;
	struct timespec anim_last;
	struct timespec now;
	struct timespec suspended_at;
	struct main_animation *active_animation;
	const struct mview_bone_matrix *bones;
	const char *operation;
	const char *reason;
	const char *clip_name;
	const char *shading_text;
	double dt;
	uint32_t completed;
	uint32_t hitches;
	uint32_t stale;
	uint32_t clip;
	int shading;
	int want_rig;
	int want_tour;
	int match;
	int animate;
	int anim_started;
	int redraw;
	int resting;
	int status;
	VkResult result;
	VkResult cleanup;

	/* Nothing is owned before the first step, so cleanup is always safe. */
	memset(&model, 0, sizeof(model));
	memset(&rig, 0, sizeof(rig));
	memset(&animation, 0, sizeof(animation));
	memset(&camera, 0, sizeof(camera));
	memset(&window, 0, sizeof(window));
	memset(&renderer, 0, sizeof(renderer));
	memset(&anim_last, 0, sizeof(anim_last));
	memset(&suspended_at, 0, sizeof(suspended_at));
	active_animation = NULL;
	clip_name = NULL;
	want_rig = 0;
	want_tour = 0;
	animate = 0;
	anim_started = 0;
	resting = 0;

	/* Argument failure starts no connection or GPU namespace. */
	status = options_parse(argc, argv, &options);
	if (status != 0) {
		fprintf(stderr, "usage: mview [--display=NAME] [--model=DIR] [--animate=NAME|all|none] [--token=NAME] [--frames=N] [--timeout-s=N] [--spin=SECONDS] [--shading=vertex|pixel] [--windowed] [--size=WxH] [--content=none|video|game] [--present=fifo|mailbox|immediate] [--copies=N] [--draws=instanced|each] [--submits=N] [--inflight=N] [--cull=all] [--images=N] [--texture=on|off] [--device=TEXT] [--depth=clear|load] [--color=clear|load] [--gpu-times] [--direct] [--offscreen [--shot=FILE.ppm] [--zoom=N] [--look=XxY] [--shots=DIR] [--turn=DEG] [--pitch=DEG] [--first=N] [--fps=N]]\n");
		return 2;
	}

	/* The run's deadline counts from here. */
	clock_gettime(CLOCK_MONOTONIC, &start);

	/* Reads the model before any window, so a bad model fails fast. */
	completed = 0U;
	result = VK_SUCCESS;
	reason = "quit";
	operation = "mview_model_load";
	status = mview_model_load(&model, options.model);
	if (status != 0) {
		fprintf(stderr, "MVIEW MODEL ERROR run=%s %s\n", options.token, model.error);
		goto cleanup;
	}

	/* Unlit models always select unlit shading; lit models honor --shading. */
	status = main_model_is_unlit(&model);
	if (status != 0) {
		shading = MVIEW_SHADING_UNLIT;
		shading_text = " shading=unlit";
	} else if (options.pixel_shading != 0) {
		shading = MVIEW_SHADING_PIXEL;
		shading_text = " shading=pixel";
	} else {
		shading = MVIEW_SHADING_VERTEX;
		shading_text = "";
	}
	status = 0;

	/* Decides whether to load a rig: explicit --animate, or v2 rig default tour. */
	if (options.animate != NULL) {
		match = main_strcasecmp(options.animate, "none");
		if (match == 0) {
			want_rig = 0;
		} else {
			want_rig = 1;
			match = main_strcasecmp(options.animate, "all");
			if (match == 0) {
				want_tour = 1;
			} else {
				clip_name = options.animate;
			}
		}
	} else {
		match = main_rig_is_v2(options.model);
		if (match != 0) {
			want_rig = 1;
			want_tour = 1;
		}
	}

	/* Loads the skeleton weights and clips when animation is active. */
	if (want_rig != 0) {
		operation = "mview_rig_load";
		status = mview_rig_load(&rig, options.model, model.vertex_count);
		if (status != 0) {
			fprintf(stderr, "MVIEW RIG ERROR run=%s %s\n", options.token, rig.error);
			goto cleanup;
		}

		if (clip_name != NULL) {
			operation = "mview_rig_find_clip";
			status = mview_rig_find_clip(&rig, clip_name, &animation.clip_index);
			if (status != 0) {
				fprintf(stderr, "MVIEW RIG ERROR run=%s clip '%s' not found; available:", options.token, clip_name);
				for (clip = 0U; clip < rig.clip_count; clip++)
					fprintf(stderr, "%s %s", clip == 0U ? "" : ",", rig.clips[clip].name);
				fprintf(stderr, "\n");
				goto cleanup;
			}
		} else {
			animation.clip_index = 0U;
		}

		animation.pose = calloc(rig.bone_count, sizeof(*animation.pose));
		if (animation.pose == NULL) {
			operation = "calloc";
			status = -1;
			goto cleanup;
		}

		if (rig.version == 2U) {
			animation.v2_pose = calloc(rig.bone_count, sizeof(*animation.v2_pose));
			animation.v2_fade_from = calloc(rig.bone_count, sizeof(*animation.v2_fade_from));
			if (animation.v2_pose == NULL || animation.v2_fade_from == NULL) {
				operation = "calloc";
				status = -1;
				goto cleanup;
			}
			memcpy(animation.v2_pose, rig.rest, (size_t)rig.bone_count * sizeof(*animation.v2_pose));
			memcpy(animation.v2_fade_from, rig.rest, (size_t)rig.bone_count * sizeof(*animation.v2_fade_from));
		} else {
			animation.v1_fade_from = calloc(rig.bone_count, sizeof(*animation.v1_fade_from));
			if (animation.v1_fade_from == NULL) {
				operation = "calloc";
				status = -1;
				goto cleanup;
			}
		}

		animation.rig = &rig;
		animation.tour = want_tour;
		animation.fade = 1.0;
		animation.clip_time = 0.0;
		animation.started = 0;
		active_animation = &animation;
		animate = 1;
	}

	/* Publishes what is about to be shown; optional flags appear at the end. */
	printf(
		"MVIEW START run=%s model=%s vertices=%u triangles=%u materials=%u textures=%u%s%s",
		options.token,
		options.model,
		model.vertex_count,
		model.triangle_count,
		model.material_count,
		model.texture_count,
		shading_text,
		options.plain != 0 ? " texture=off" : "");
	if (animate != 0)
		printf(" animate=%s", animation.tour != 0 ? "all" : rig.clips[animation.clip_index].name);
	printf("\n");
	fflush(stdout);

	/* Input events apply to the camera from the first dispatch on. */
	mview_input_init(&input, &camera, options.token, 0U);

	/* Without a window the frames are drawn offscreen and the run ends after them. */
	if (options.offscreen) {
		result = mview_renderer_open(&renderer, NULL, options.width, options.height, shading, options.present,
					     options.copies, options.each_draw, options.submits, options.inflight, options.cull_all, options.images,
					     options.plain, options.device, 0, options.depth_load, options.color_load, options.gpu_times, animate);
		operation = renderer.operation;
		if (result == VK_SUCCESS) {
			main_device_log(options.token, &renderer);
			result = mview_renderer_load(&renderer, &model, animate != 0 ? &rig : NULL);
			operation = renderer.operation;
		}
		if (result == VK_SUCCESS) {
			result = main_offscreen(&options, &model, active_animation, &camera, &renderer, &completed);
			operation = renderer.operation;
		}
		if (result != VK_SUCCESS)
			status = -1;
		reason = "frames";
		goto cleanup;
	}

	/* Direct: no window or compositor; the frames go to a display of the GPU. */
	if (options.direct) {
		result = mview_renderer_open(&renderer, NULL, options.size_set ? options.width : 0U, options.size_set ? options.height : 0U,
					     shading, options.present, options.copies, options.each_draw, options.submits, options.inflight,
					     options.cull_all, options.images, options.plain, options.device, 1, options.depth_load, options.color_load,
					     options.gpu_times, animate);
		operation = renderer.operation;
		if (result == VK_SUCCESS) {
			main_device_log(options.token, &renderer);
			printf("MVIEW DISPLAY run=%s width=%u height=%u\n", options.token, renderer.extent.width, renderer.extent.height);
			printf("MVIEW PRESENT run=%s asked=%s mode=%s format=%u images=%u copies=%u draws=%s submits=%u inflight=%u\n",
			    options.token,
			    main_present_name(options.present),
			    main_present_name(renderer.present_mode),
			    (unsigned)renderer.format,
			    renderer.count,
			    options.copies,
			    options.each_draw != 0 ? "each" : "instanced",
			    options.submits,
			    options.inflight);
			fflush(stdout);
			result = mview_renderer_load(&renderer, &model, animate != 0 ? &rig : NULL);
			operation = renderer.operation;
		}
		if (result == VK_SUCCESS) {
			result = main_direct(&options, &model, active_animation, &camera, &renderer, &completed, &reason);
			operation = renderer.operation;
		}
		if (result != VK_SUCCESS)
			status = -1;
		goto cleanup;
	}

	/* Creates the configured fullscreen window and binds the seat if there is one. */
	operation = "mview_window_open";
	status = mview_window_open(&window, options.display, &input, options.width, options.height, !options.windowed, options.content);
	if (status != 0)
		goto cleanup;

	/* The size the window was configured to, which the compositor's bounds may have cut (for the harness). */
	printf("MVIEW WINDOW run=%s width=%u height=%u bounds=%ux%u\n", options.token, window.width, window.height, window.bounds_width, window.bounds_height);
	fflush(stdout);

	/* Creates renderer ownership only after the native surface is configured. */
	result = mview_renderer_open(&renderer, &window, 0U, 0U, shading, options.present, options.copies, options.each_draw, options.submits,
				     options.inflight, options.cull_all, options.images, options.plain, options.device, 0, 0, 0, 0, animate);
	operation = renderer.operation;
	if (result != VK_SUCCESS) {
		status = -1;
		goto cleanup;
	}

	/* The device and formats the renderer took (for the harness). */
	main_device_log(options.token, &renderer);

	/* The presentation mode the swapchain took, the copies drawn and the content said (for the harness). */
	printf(
		"MVIEW PRESENT run=%s asked=%s mode=%s format=%u images=%u copies=%u draws=%s submits=%u inflight=%u content=%u content_manager=%d\n",
		options.token,
		main_present_name(options.present),
		main_present_name(renderer.present_mode),
		(unsigned)renderer.format,
		renderer.count,
		options.copies,
		options.each_draw != 0 ? "each" : "instanced",
		options.submits,
		options.inflight,
		options.content,
		window.content_manager != NULL ? 1 : 0);
	fflush(stdout);

	/* Uploads geometry and textures. */
	result = mview_renderer_load(&renderer, &model, animate != 0 ? &rig : NULL);
	operation = renderer.operation;
	if (result != VK_SUCCESS) {
		status = -1;
		goto cleanup;
	}

	/* The first view frames the whole model from the front. */
	mview_camera_fit(&camera, model.minimum, model.maximum, renderer.extent.width, renderer.extent.height);
	input.height = renderer.extent.height;

	/*
	 * Draws on demand: the first frame, after every view change and after a
	 * resize.  A frame count, spin or animation makes every iteration draw.
	 */
	redraw = 1;
	stale = 0U;
	memset(&spin, 0, sizeof(spin));
	for (;;) {
		/* An idle viewer sleeps on the connection instead of spinning. */
		operation = "mview_window_dispatch";
		if (window.suspended != 0) {
			/* Nothing is drawn while the window is not seen, whatever the run asks for. */
			status = mview_window_dispatch(&window, MAIN_SUSPENDED_WAIT);
		} else if (redraw != 0 || options.frames != 0U || options.spin != 0U || animate != 0) {
			status = mview_window_dispatch(&window, 0);
		} else {
			status = mview_window_dispatch(&window, MAIN_IDLE_WAIT);
		}

		/* A broken compositor connection ends the run as a failure. */
		if (status != 0)
			break;

		/* The compositor closing the window ends the run normally. */
		if (window.closed != 0) {
			reason = "closed";
			break;
		}

		/* A quit key ends the run after the events it arrived with. */
		mview_input_flush(&input);
		if (input.quit != 0) {
			reason = "quit";
			break;
		}

		/* Applies any clip selection or tour shortcut from keyboard input. */
		main_anim_apply_input(active_animation, &input);

		/* The deadline ends the run normally. */
		status = main_expired(&start, options.timeout);
		if (status != 0) {
			status = 0;
			reason = "timeout";
			break;
		}

		/* A new configured size replaces the swapchain; the camera is kept. */
		if (window.resized != 0) {
			window.resized = 0;
			result = mview_renderer_recreate(&renderer, window.width, window.height);
			operation = renderer.operation;
			if (result != VK_SUCCESS) {
				status = -1;
				break;
			}

			input.height = renderer.extent.height;
			redraw = 1;
		}

		/* A changed view needs a new frame. */
		if (input.changed != 0)
			redraw = 1;

		/* A window that is not seen draws nothing; when its rest began is noted once. */
		if (window.suspended != 0) {
			if (resting == 0) {
				clock_gettime(CLOCK_MONOTONIC, &suspended_at);
				resting = 1;
			}

			/* A frame is owed for when it is seen again. */
			redraw = 1;
			continue;
		}

		/* Seen again: the spin goes on from where it stopped, and the animation with no time passed. */
		if (resting != 0) {
			main_spin_resume(&spin, &suspended_at);
			resting = 0;
			anim_started = 0;
		}

		/* The spin demonstration turns the model by the time since it began and draws every frame. */
		if (options.spin != 0U) {
			if (spin.started == 0) {
				/* The stages are reported over the spin; the frames before it are dropped. */
				memset(renderer.stage_cycles, 0, sizeof(renderer.stage_cycles));
				renderer.stage_frames = 0U;
				mview_renderer_span(&renderer, 0);
			}

			main_spin_turn(&spin, &camera);
			redraw = 1;
		}

		/* Nothing to draw: wait for the next event. */
		if (redraw == 0 && options.frames == 0U && animate == 0)
			continue;

		/* Advances the active clip or tour from monotonic elapsed time. */
		bones = NULL;
		if (active_animation != NULL) {
			clock_gettime(CLOCK_MONOTONIC, &now);
			if (anim_started == 0) {
				anim_last = now;
				anim_started = 1;
				dt = 0.0;
			} else {
				dt = main_seconds(&anim_last, &now);
				anim_last = now;
				if (dt > MAIN_DT_MAX)
					dt = MAIN_DT_MAX;
			}
			main_anim_step(active_animation, dt);
			bones = active_animation->pose;
		}

		/* Draws and presents the current view. */
		result = mview_renderer_draw(&renderer, &model, &camera, bones);
		operation = renderer.operation;
		if (result == VK_ERROR_OUT_OF_DATE_KHR) {
			/* Nothing was presented; a bounded number of replacements is tried. */
			stale++;
			if (stale > MAIN_RECREATE_LIMIT) {
				status = -1;
				break;
			}

			result = mview_renderer_recreate(&renderer, window.width, window.height);
			operation = renderer.operation;
			if (result != VK_SUCCESS) {
				status = -1;
				break;
			}

			input.height = renderer.extent.height;
			continue;
		}

		/* Any other failure ends the run. */
		if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
			status = -1;
			break;
		}

		/* The frame was presented; the first one and each changed one are logged. */
		stale = 0U;
		completed++;
		if (completed == 1U || input.changed != 0)
			main_frame_log(options.token, completed, &camera);

		/* The presented frame shows every change applied so far. */
		input.changed = 0;
		redraw = 0;

		/* A presented frame on a mismatched chain replaces the chain before the next one. */
		if (result == VK_SUBOPTIMAL_KHR) {
			result = mview_renderer_recreate(&renderer, window.width, window.height);
			operation = renderer.operation;
			if (result != VK_SUCCESS) {
				status = -1;
				break;
			}

			input.height = renderer.extent.height;
			redraw = 1;
		}

		/* A frame count ends the run once reached. */
		if (options.frames != 0U && completed >= options.frames) {
			reason = "frames";
			break;
		}

		/* The spin demonstration counts the frame and ends once its time is up. */
		if (options.spin != 0U) {
			hitches = spin.hitches;
			status = main_spin_presented(&spin, options.token, options.spin);
			if (spin.hitches != hitches && spin.hitches <= MAIN_HITCH_LINES) {
				/* The stages of the frame before the gap, in millions of counter cycles. */
				printf("MVIEW HITCH STAGES run=%s acquire=%.2f record=%.2f submit=%.2f present=%.2f fence=%.2f\n",
				    options.token,
				    (double)renderer.stage_last[MVIEW_STAGE_ACQUIRE] / 1e6,
				    (double)renderer.stage_last[MVIEW_STAGE_RECORD] / 1e6,
				    (double)renderer.stage_last[MVIEW_STAGE_SUBMIT] / 1e6,
				    (double)renderer.stage_last[MVIEW_STAGE_PRESENT] / 1e6,
				    (double)renderer.stage_last[MVIEW_STAGE_FENCE] / 1e6);
				fflush(stdout);
			}
			if (status != 0) {
				mview_renderer_span(&renderer, 1);
				mview_renderer_report_stages(&renderer, options.token, main_seconds(&spin.start, &spin.last));
				status = 0;
				reason = "spin";
				break;
			}
		}
	}

cleanup:
	/* Cleanup never overwrites the operation that explains a failed step. */
	cleanup = mview_renderer_close(&renderer);
	mview_window_close(&window);
	free(animation.v1_fade_from);
	free(animation.v2_fade_from);
	free(animation.v2_pose);
	free(animation.pose);
	mview_rig_free(&rig);
	mview_model_free(&model);
	if (status != 0 ||
	    result != VK_SUCCESS ||
	    cleanup != VK_SUCCESS) {
		fprintf(
			stderr,
			"MVIEW FAILED run=%s api=%s result=%d cleanup=%d errno=%d frames=%u\n",
			options.token,
			operation,
			(int)result,
			(int)cleanup,
			errno,
			completed);

		/* A display another process holds (the compositor, usually) cannot be taken. */
		if (result == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
			fprintf(stderr, "mview: display held by another process (compositor?)\n");
		return 1;
	}

	/* Reports the run only after every owner has been released. */
	printf("MVIEW DONE run=%s frames=%u reason=%s\n", options.token, completed, reason);
	fflush(stdout);

	/* Succeeded: the run ended by request and released everything. */
	return 0;
}

/* Parses the display, model, token and run bounds. */
static int
options_parse(
	int argc,
	char **argv,
	struct main_options *options)
{
	int index;
	int match;
	int status;

	/* Without options the viewer shows the installed model until quit. */
	memset(options, 0, sizeof(*options));
	options->model = MAIN_DEFAULT_MODEL;
	options->token = "manual";
	options->width = 640U;
	options->height = 480U;
	options->content = WP_CONTENT_TYPE_V1_TYPE_NONE;
	options->present = VK_PRESENT_MODE_FIFO_KHR;
	options->copies = 1U;
	options->submits = 1U;
	options->inflight = 1U;
	options->zoom = 1U;
	options->fps = MAIN_FPS_DEFAULT;

	/* Applies each explicit option in command-line order. */
	for (index = 1; index < argc; index++) {
		/* An explicit display name cannot be empty. */
		match = strncmp(argv[index], "--display=", 10U);
		if (match == 0) {
			options->display = argv[index] + 10U;
			if (*options->display == '\0')
				return -1;

			/* Immutable argv storage keeps the name valid through setup. */
			continue;
		}

		/* An explicit model directory cannot be empty. */
		match = strncmp(argv[index], "--model=", 8U);
		if (match == 0) {
			options->model = argv[index] + 8U;
			if (*options->model == '\0')
				return -1;

			/* The directory is checked when the model is read. */
			continue;
		}

		/* An explicit animation clip name cannot be empty. */
		match = strncmp(argv[index], "--animate=", 10U);
		if (match == 0) {
			options->animate = argv[index] + 10U;
			if (*options->animate == '\0')
				return -1;

			/* The clip is checked against rig.txt after the model is read. */
			continue;
		}

		/* The offscreen frame rate mapping frame numbers to animation seconds. */
		match = strncmp(argv[index], "--fps=", 6U);
		if (match == 0) {
			status = option_number(argv[index] + 6U, MAIN_FPS_MAX, &options->fps);
			if (status != 0 || options->fps == 0U)
				return -1;
			options->fps_set = 1;
			continue;
		}

		/* The token labels every log line and must be a plain word. */
		match = strncmp(argv[index], "--token=", 8U);
		if (match == 0) {
			options->token = argv[index] + 8U;
			status = option_token(options->token);
			if (status != 0)
				return -1;

			/* The accepted token is used unchanged. */
			continue;
		}

		/* Zero frames means until quit; a positive count draws continuously. */
		match = strncmp(argv[index], "--frames=", 9U);
		if (match == 0) {
			status = option_number(argv[index] + 9U, 1000000U, &options->frames);
			if (status != 0)
				return -1;

			/* The bound applies from the first frame. */
			continue;
		}

		/* Zero seconds means no deadline. */
		match = strncmp(argv[index], "--spin=", 7U);
		if (match == 0) {
			status = option_number(argv[index] + 7U, 3600U, &options->spin);
			if (status != 0)
				return status;
			continue;
		}

		/* The lighting: per vertex (the default) or per pixel. */
		match = strncmp(argv[index], "--shading=", 10U);
		if (match == 0) {
			match = strcmp(argv[index] + 10U, "pixel");
			if (match == 0) {
				options->pixel_shading = 1;
				continue;
			}

			/* Anything but the two names is refused. */
			match = strcmp(argv[index] + 10U, "vertex");
			if (match != 0)
				return -1;
			options->pixel_shading = 0;
			continue;
		}

		/* Straight to a display of the GPU, with no compositor. */
		match = strcmp(argv[index], "--direct");
		if (match == 0) {
			options->direct = 1;
			continue;
		}

		/* No window: the frames are drawn offscreen. */
		match = strcmp(argv[index], "--offscreen");
		if (match == 0) {
			options->offscreen = 1;
			continue;
		}

		/* How much nearer an offscreen run looks. */
		match = strncmp(argv[index], "--zoom=", 7U);
		if (match == 0) {
			status = option_number(argv[index] + 7U, MAIN_ZOOM_MAX, &options->zoom);
			if (status != 0 || options->zoom == 0U)
				return -1;
			continue;
		}

		/* The pixel of the framed view an offscreen run looks at. */
		match = strncmp(argv[index], "--look=", 7U);
		if (match == 0) {
			status = option_size(argv[index] + 7U, &options->look_x, &options->look_y);
			if (status != 0)
				return -1;
			options->look_set = 1;
			continue;
		}

		/* Where an offscreen run writes its last frame. */
		match = strncmp(argv[index], "--shot=", 7U);
		if (match == 0) {
			options->shot = argv[index] + 7U;
			if (*options->shot == '\0')
				return -1;
			continue;
		}

		/* The directory an offscreen run writes every frame to. */
		match = strncmp(argv[index], "--shots=", 8U);
		if (match == 0) {
			options->shots = argv[index] + 8U;
			if (*options->shots == '\0')
				return -1;

			/* A frame's file name is appended to it, so it must leave room. */
			if (strlen(options->shots) >= MVIEW_PATH_MAX - 32U)
				return -1;
			continue;
		}

		/* The turn about the vertical axis after each offscreen frame. */
		match = strncmp(argv[index], "--turn=", 7U);
		if (match == 0) {
			status = option_degrees(argv[index] + 7U, 360.0, &options->turn);
			if (status != 0)
				return -1;
			continue;
		}

		/* The frames of the turn an offscreen run starts after. */
		match = strncmp(argv[index], "--first=", 8U);
		if (match == 0) {
			status = option_number(argv[index] + 8U, 9999U, &options->first);
			if (status != 0)
				return -1;
			continue;
		}

		/* The tilt of an offscreen run's first view. */
		match = strncmp(argv[index], "--pitch=", 8U);
		if (match == 0) {
			status = option_degrees(argv[index] + 8U, 89.0, &options->pitch);
			if (status != 0)
				return -1;
			continue;
		}

		/* Whether the model is coloured by its textures (the default) or without sampling any. */
		match = strcmp(argv[index], "--texture=on");
		if (match == 0) {
			options->plain = 0;
			continue;
		}
		match = strcmp(argv[index], "--texture=off");
		if (match == 0) {
			options->plain = 1;
			continue;
		}

		/* The physical device whose name contains this text. */
		match = strncmp(argv[index], "--device=", 9U);
		if (match == 0) {
			options->device = argv[index] + 9U;
			if (*options->device == '\0')
				return -1;
			continue;
		}

		/* A window the compositor places, not fullscreen. */
		match = strcmp(argv[index], "--windowed");
		if (match == 0) {
			options->windowed = 1;
			continue;
		}

		/* The size the window asks for when the compositor leaves it to the viewer. */
		match = strncmp(argv[index], "--size=", 7U);
		if (match == 0) {
			status = option_size(argv[index] + 7U, &options->width, &options->height);
			if (status != 0)
				return -1;
			options->size_set = 1;
			continue;
		}

		/* The content the window says it shows. */
		match = strncmp(argv[index], "--content=", 10U);
		if (match == 0) {
			status = option_content(argv[index] + 10U, &options->content);
			if (status != 0)
				return -1;
			continue;
		}

		/* The presentation mode asked of the swapchain. */
		match = strncmp(argv[index], "--present=", 10U);
		if (match == 0) {
			status = option_present(argv[index] + 10U, &options->present);
			if (status != 0)
				return -1;
			continue;
		}

		/* The copies of the model drawn each frame (none is checked below: only a direct run may draw none). */
		match = strncmp(argv[index], "--copies=", 9U);
		if (match == 0) {
			status = option_number(argv[index] + 9U, MAIN_COPIES_MAX, &options->copies);
			if (status != 0)
				return -1;
			continue;
		}

		/* The depth image cleared (the default) or loaded as the frame before left it. */
		match = strcmp(argv[index], "--depth=clear");
		if (match == 0) {
			options->depth_load = 0;
			continue;
		}
		match = strcmp(argv[index], "--depth=load");
		if (match == 0) {
			options->depth_load = 1;
			continue;
		}

		/* The colour image cleared (the default) or loaded as the frame before left it. */
		match = strcmp(argv[index], "--color=clear");
		if (match == 0) {
			options->color_load = 0;
			continue;
		}
		match = strcmp(argv[index], "--color=load");
		if (match == 0) {
			options->color_load = 1;
			continue;
		}

		/* The GPU's own time for each stage of a frame. */
		match = strcmp(argv[index], "--gpu-times");
		if (match == 0) {
			options->gpu_times = 1;
			continue;
		}

		/* One instanced draw a material group, or each copy its own draws. */
		match = strcmp(argv[index], "--draws=instanced");
		if (match == 0) {
			options->each_draw = 0;
			continue;
		}
		match = strcmp(argv[index], "--draws=each");
		if (match == 0) {
			options->each_draw = 1;
			continue;
		}

		/* Every triangle culled, for measuring the vertex work alone. */
		match = strcmp(argv[index], "--cull=all");
		if (match == 0) {
			options->cull_all = 1;
			continue;
		}

		/* The frames in flight, one or two. */
		match = strncmp(argv[index], "--inflight=", 11U);
		if (match == 0) {
			status = option_number(argv[index] + 11U, MVIEW_INFLIGHT_MAX, &options->inflight);
			if (status != 0)
				return -1;
			if (options->inflight == 0U)
				return -1;
			continue;
		}

		/* The submissions of a frame, at least one. */
		match = strncmp(argv[index], "--submits=", 10U);
		if (match == 0) {
			status = option_number(argv[index] + 10U, MAIN_SUBMITS_MAX, &options->submits);
			if (status != 0)
				return -1;
			if (options->submits == 0U)
				return -1;
			continue;
		}

		/* The swapchain's image count, two to eight. */
		match = strncmp(argv[index], "--images=", 9U);
		if (match == 0) {
			status = option_number(argv[index] + 9U, MAIN_IMAGES_MAX, &options->images);
			if (status != 0)
				return -1;
			if (options->images < 2U)
				return -1;
			continue;
		}

		/* Zero seconds means no deadline. */
		match = strncmp(argv[index], "--timeout-s=", 12U);
		if (match == 0) {
			status = option_number(argv[index] + 12U, 86400U, &options->timeout);
			if (status != 0)
				return -1;

			/* The deadline counts from program start. */
			continue;
		}

		/* Unknown options cannot silently change the intended run. */
		return -1;
	}

	/* The plain colouring has no per-pixel shader. */
	if (options->plain != 0 && options->pixel_shading != 0)
		return -1;

	/* A frame's file name has four digits. */
	if (options->shots != NULL && options->frames > 9999U)
		return -1;

	/* A direct run has no Wayland connection, window or offscreen image. */
	if (options->direct != 0 && (options->offscreen != 0 || options->display != NULL || options->windowed != 0 || options->content != WP_CONTENT_TYPE_V1_TYPE_NONE))
		return -1;

	/* No copies is an empty pass, a direct run's measurement. */
	if (options->copies == 0U && options->direct == 0)
		return -1;

	/* A frame that loads is one submission, so that the pass that loads is the whole frame. */
	if ((options->depth_load != 0 || options->color_load != 0) && options->submits != 1U)
		return -1;

	/* The GPU's timestamps are read after each frame's own fence, so an offscreen or direct run with one frame in flight has them. */
	if (options->gpu_times != 0 && ((options->offscreen == 0 && options->direct == 0) || options->inflight != 1U))
		return -1;

	/* Skipped frames are an offscreen run's, and fewer than it draws. */
	if (options->first != 0U && (options->offscreen == 0 || options->first >= (options->frames != 0U ? options->frames : 1U)))
		return -1;

	/* Offscreen animation frame rate applies only to offscreen runs. */
	if (options->fps_set != 0 && options->offscreen == 0)
		return -1;

	/* Succeeded: every option has a finite, understood meaning. */
	return 0;
}

/* Parses WIDTHxHEIGHT, each from 64 to 4096. */
static int
option_size(
	const char *text,
	uint32_t *width,
	uint32_t *height)
{
	char *end;
	unsigned long parsed;

	/* The width, then an x. */
	parsed = strtoul(text, &end, 10);
	if (end == text || *end != 'x' || parsed < 64UL || parsed > 4096UL)
		return -1;
	*width = (uint32_t)parsed;

	/* The height, then the end. */
	text = end + 1;
	parsed = strtoul(text, &end, 10);
	if (end == text || *end != '\0' || parsed < 64UL || parsed > 4096UL)
		return -1;
	*height = (uint32_t)parsed;

	/* Succeeded. */
	return 0;
}

/* Parses a decimal number of degrees, finite and no more than limit either way. */
static int
option_degrees(
	const char *text,
	double limit,
	float *value)
{
	char *end;
	double parsed;
	int finite;

	/* The number, with nothing after it. */
	parsed = strtod(text, &end);
	if (end == text || *end != '\0')
		return -1;

	/* An infinity or a not-a-number is refused. */
	finite = isfinite(parsed);
	if (finite == 0)
		return -1;

	/* The angle stays within the limit. */
	if (fabs(parsed) > limit)
		return -1;
	*value = (float)parsed;

	/* Succeeded. */
	return 0;
}

/* Parses the content type's name: none, video or game. */
static int
option_content(
	const char *text,
	uint32_t *content)
{
	int match;

	/* No content type said. */
	match = strcmp(text, "none");
	if (match == 0) {
		*content = WP_CONTENT_TYPE_V1_TYPE_NONE;
		return 0;
	}

	/* A video. */
	match = strcmp(text, "video");
	if (match == 0) {
		*content = WP_CONTENT_TYPE_V1_TYPE_VIDEO;
		return 0;
	}

	/* A game: the compositor may show the fullscreen window straight on the display. */
	match = strcmp(text, "game");
	if (match == 0) {
		*content = WP_CONTENT_TYPE_V1_TYPE_GAME;
		return 0;
	}

	/* Anything else is refused. */
	return -1;
}

/* Parses the presentation mode's name: fifo, mailbox or immediate. */
static int
option_present(
	const char *text,
	VkPresentModeKHR *present)
{
	int match;

	/* One image a display refresh, the default. */
	match = strcmp(text, "fifo");
	if (match == 0) {
		*present = VK_PRESENT_MODE_FIFO_KHR;
		return 0;
	}

	/* The newest image replaces a waiting one: the frame rate is the GPU's. */
	match = strcmp(text, "mailbox");
	if (match == 0) {
		*present = VK_PRESENT_MODE_MAILBOX_KHR;
		return 0;
	}

	/* Every image shown at once, tearing allowed. */
	match = strcmp(text, "immediate");
	if (match == 0) {
		*present = VK_PRESENT_MODE_IMMEDIATE_KHR;
		return 0;
	}

	/* Anything else is refused. */
	return -1;
}

/* Names a presentation mode as --present does. */
static const char *
main_present_name(
	VkPresentModeKHR present)
{
	/* The three modes the option names. */
	if (present == VK_PRESENT_MODE_FIFO_KHR)
		return "fifo";
	if (present == VK_PRESENT_MODE_MAILBOX_KHR)
		return "mailbox";
	if (present == VK_PRESENT_MODE_IMMEDIATE_KHR)
		return "immediate";

	/* Succeeded: another mode, which the viewer never asks for. */
	return "other";
}

/* Compares two ASCII strings without regard to letter case. */
static int
main_strcasecmp(
	const char *left,
	const char *right)
{
	unsigned char first;
	unsigned char second;

	/* Folds ASCII uppercase letters to lowercase while scanning both strings. */
	for (;;) {
		first = (unsigned char)*left;
		second = (unsigned char)*right;
		if (first >= 'A' && first <= 'Z')
			first = (unsigned char)(first - 'A' + 'a');
		if (second >= 'A' && second <= 'Z')
			second = (unsigned char)(second - 'A' + 'a');
		if (first != second || first == '\0')
			return (int)first - (int)second;
		left++;
		right++;
	}
}

/* Reports nonzero when every material of model requests unlit shading. */
static int
main_model_is_unlit(
	const struct mview_model *model)
{
	uint32_t index;

	/* Models without materials stay on the default lit path. */
	if (model->material_count == 0U)
		return 0;

	/* Requires every material to opt into unlit shading. */
	for (index = 0U; index < model->material_count; index++) {
		if (model->materials[index].unlit == 0)
			return 0;
	}

	/* Succeeded: every material is unlit. */
	return 1;
}

/*
 * Reports whether directory/rig.txt exists and declares the mview-rig 2 format.
 *
 * Only v2 rigs start touring automatically when --animate is omitted, keeping
 * v1 rigs static by default and leaving models without rig.txt untouched.
 */
static int
main_rig_is_v2(
	const char *directory)
{
	char path[MVIEW_PATH_MAX];
	char line[64];
	FILE *file;
	size_t length;
	int written;
	int match;
	int result;

	/* Builds directory/rig.txt without exceeding the viewer path limit. */
	written = snprintf(path, sizeof(path), "%s/rig.txt", directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 0;

	/* A model without a rig file stays static. */
	file = fopen(path, "r");
	if (file == NULL)
		return 0;

	/* Finds the first non-empty, non-comment line and compares its header. */
	result = 0;
	while (fgets(line, (int)sizeof(line), file) != NULL) {
		length = strlen(line);
		while (length > 0U &&
		       (line[length - 1U] == '\n' ||
			line[length - 1U] == '\r' ||
			line[length - 1U] == ' ' ||
			line[length - 1U] == '\t')) {
			line[length - 1U] = '\0';
			length--;
		}

		if (length == 0U || line[0] == '#')
			continue;

		match = strcmp(line, "mview-rig 2");
		if (match == 0)
			result = 1;
		break;
	}

	fclose(file);

	/* Reports whether the rig header requests v2 tour playback. */
	return result;
}

/*
 * Switches playback to clip_index, snapshotting the current blended pose so
 * the transition crossfades smoothly even when switched mid-crossfade.
 */
static void
main_anim_select(
	struct main_animation *animation,
	uint32_t clip_index)
{
	uint32_t count;

	/* Wraps clip_index safely into the rig's clip table. */
	count = animation->rig->clip_count;
	if (count == 0U)
		return;
	clip_index %= count;

	/* Captures the current pose as the crossfade origin once playback started. */
	if (animation->started != 0) {
		if (animation->rig->version == 2U) {
			memcpy(
				animation->v2_fade_from,
				animation->v2_pose,
				(size_t)animation->rig->bone_count * sizeof(*animation->v2_pose));
		} else {
			memcpy(
				animation->v1_fade_from,
				animation->pose,
				(size_t)animation->rig->bone_count * sizeof(*animation->pose));
		}
		animation->fade = 0.0;
	} else {
		animation->fade = 1.0;
	}

	animation->clip_index = clip_index;
	animation->clip_time = 0.0;

	/* Succeeded: the new clip is active from time zero. */
	return;
}

/* Applies any pending keyboard clip command and clears it from input. */
static void
main_anim_apply_input(
	struct main_animation *animation,
	struct mview_input *input)
{
	enum mview_clip_command command;
	uint32_t index;
	uint32_t count;

	/* Consumes the command even if no rig is loaded. */
	command = input->clip_command;
	index = input->clip_index;
	input->clip_command = MVIEW_CLIP_CMD_NONE;
	input->clip_index = 0U;
	if (command == MVIEW_CLIP_CMD_NONE)
		return;

	if (animation == NULL || animation->rig == NULL || animation->rig->clip_count == 0U)
		return;

	count = animation->rig->clip_count;
	if (command == MVIEW_CLIP_CMD_SELECT) {
		if (index < count) {
			animation->tour = 0;
			main_anim_select(animation, index);
		}
	} else if (command == MVIEW_CLIP_CMD_PREV) {
		animation->tour = 0;
		main_anim_select(animation, (animation->clip_index + count - 1U) % count);
	} else if (command == MVIEW_CLIP_CMD_NEXT) {
		animation->tour = 0;
		main_anim_select(animation, (animation->clip_index + 1U) % count);
	} else if (command == MVIEW_CLIP_CMD_TOUR) {
		animation->tour = 1;
	}

	/* Succeeded: the clip command has been applied. */
	return;
}

/*
 * Advances animation by dt seconds, handles sequential tour clip switches and
 * smoothstep crossfading, and writes the final skinning matrices into pose[].
 */
static void
main_anim_step(
	struct main_animation *animation,
	double dt)
{
	double duration;
	double divisor;
	double target;
	double wrapped;
	float fade;
	float amount;
	uint32_t bone;
	uint32_t row;
	uint32_t column;

	/* Clamps negative deltas so time never runs backward. */
	if (dt < 0.0)
		dt = 0.0;

	/* Advances clip time and switches to the next clip when the tour dwell ends. */
	animation->clip_time += dt;
	duration = (double)animation->rig->clips[animation->clip_index].period;
	if (animation->tour != 0 && animation->rig->clip_count > 1U) {
		divisor = duration > 0.1 ? duration : 0.1;
		target = duration * ceil(MAIN_TOUR_SECONDS / divisor);
		if (animation->clip_time >= target)
			main_anim_select(animation, (animation->clip_index + 1U) % animation->rig->clip_count);
	}

	/* Samples the current clip modulo its duration. */
	duration = (double)animation->rig->clips[animation->clip_index].period;
	wrapped = duration > 0.0 ? fmod(animation->clip_time, duration) : 0.0;
	if (animation->rig->version == 2U && animation->rig->ops != NULL) {
		animation->rig->ops->sample_pose(animation->rig, animation->clip_index, wrapped, animation->v2_pose);
		if (animation->fade < 1.0) {
			animation->fade += dt / MAIN_CROSSFADE_SECONDS;
			if (animation->fade > 1.0)
				animation->fade = 1.0;
			fade = (float)animation->fade;
			amount = fade * fade * (3.0f - 2.0f * fade);
			animation->rig->ops->blend_pose(animation->rig, animation->v2_fade_from, amount, animation->v2_pose);
		}
		animation->rig->ops->skin_pose(animation->rig, animation->v2_pose, animation->pose);
	} else {
		mview_rig_sample(animation->rig, animation->clip_index, wrapped, animation->pose);
		if (animation->fade < 1.0) {
			animation->fade += dt / MAIN_CROSSFADE_SECONDS;
			if (animation->fade > 1.0)
				animation->fade = 1.0;
			fade = (float)animation->fade;
			amount = fade * fade * (3.0f - 2.0f * fade);
			for (bone = 0U; bone < animation->rig->bone_count; bone++) {
				for (row = 0U; row < 3U; row++) {
					for (column = 0U; column < 4U; column++) {
						animation->pose[bone].row[row][column] =
							animation->v1_fade_from[bone].row[row][column] +
							(animation->pose[bone].row[row][column] -
							 animation->v1_fade_from[bone].row[row][column]) * amount;
					}
				}
			}
		}
	}

	animation->started = 1;

	/* Succeeded: animation->pose holds the skinning matrices for this frame. */
	return;
}

/* Rejects signs, overflow and trailing input before an option changes runtime bounds. */
static int
option_number(
	const char *text,
	uint32_t maximum,
	uint32_t *number)
{
	uint32_t parsed;
	uint32_t digit;

	/* Every numeric option has a bounded decimal grammar. */
	parsed = 0U;
	if (*text == '\0')
		return -1;

	/* Extends the parsed value only after the next decimal digit passes the bound. */
	while (*text != '\0') {
		/* Signs, prefixes and fractions are not part of the grammar. */
		if (*text < '0' || *text > '9')
			return -1;

		/* Refuses overflow before multiplication or addition can lose information. */
		digit = (uint32_t)(*text - '0');
		if (parsed > maximum / 10U ||
		    (parsed == maximum / 10U && digit > maximum % 10U))
			return -1;

		/* The checked digit advances both the value and its unconsumed input suffix. */
		parsed = parsed * 10U + digit;
		text++;
	}

	/* Publishes the option only after its entire string is accepted. */
	*number = parsed;

	/* Succeeded: the caller receives one decimal value within its requested bound. */
	return 0;
}

/* Accepts a token of 1 to 64 letters, digits, '-' and '_'. */
static int
option_token(
	const char *token)
{
	const char *position;

	/* An empty token would make log lines ambiguous. */
	if (*token == '\0')
		return -1;

	/* Whitespace and control characters cannot reach machine logs. */
	for (position = token; *position != '\0'; position++) {
		if ((*position >= 'a' && *position <= 'z') ||
		    (*position >= 'A' && *position <= 'Z') ||
		    (*position >= '0' && *position <= '9') ||
		    *position == '-' ||
		    *position == '_')
			continue;

		/* Any other character is refused. */
		return -1;
	}

	/* The harness does not accept arbitrarily long identity fields. */
	if (position - token > 64)
		return -1;

	/* Succeeded: the token is a plain bounded word. */
	return 0;
}

/* Reports whether the run's deadline, if any, has passed. */
static int
main_expired(
	const struct timespec *start,
	uint32_t timeout)
{
	struct timespec now;
	time_t elapsed;

	/* Zero means the run has no deadline. */
	if (timeout == 0U)
		return 0;

	/* Whole seconds since start are compared, rounding the start down. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	elapsed = now.tv_sec - start->tv_sec;
	if (now.tv_nsec < start->tv_nsec)
		elapsed--;

	/* The deadline has passed once the full timeout has elapsed. */
	if (elapsed >= (time_t)timeout)
		return 1;

	/* The run still has time. */
	return 0;
}

/* Prints one MVIEW FRAME line with the view the frame shows. */
static void
main_frame_log(
	const char *token,
	uint32_t frame,
	const struct mview_camera *camera)
{
	/* The same fields and precision as the input lines, so both can be compared. */
	printf(
		"MVIEW FRAME run=%s frame=%u yaw=%.2f pitch=%.2f distance=%.4f pan=%.4f,%.4f\n",
		token,
		frame,
		(double)camera->yaw,
		(double)camera->pitch,
		(double)camera->distance,
		(double)camera->pan[0],
		(double)camera->pan[1]);
	fflush(stdout);

	/* Succeeded: the frame is visible to the harness. */
	return;
}

/* Returns the seconds from one monotonic time to a later one. */
static double
main_seconds(
	const struct timespec *from,
	const struct timespec *to)
{
	double seconds;

	/* Whole seconds and the nanosecond remainder, which may be negative. */
	seconds = (double)(to->tv_sec - from->tv_sec);
	seconds += (double)(to->tv_nsec - from->tv_nsec) / 1e9;

	/* Succeeded: the difference in seconds. */
	return seconds;
}

/*
 * Turns the model about the vertical axis to where the spin should be now.
 *
 * The angle follows the clock, not the frame count, so a slow frame rate turns
 * the model just as far and the rate can be read from the frames drawn.
 */
static void
main_spin_turn(
	struct main_spin *spin,
	struct mview_camera *camera)
{
	struct timespec now;
	double target;

	/* The first spinning frame starts the clock at the current view. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (spin->started == 0) {
		spin->started = 1;
		spin->start = now;
		spin->last = now;
		spin->base_yaw = camera->yaw;
		spin->applied = 0.0;
		spin->shortest = 1e9;
	}

	/* Applies only the turn since the last frame, so the camera keeps wrapping its yaw. */
	target = MAIN_SPIN_RATE * main_seconds(&spin->start, &now);
	mview_camera_orbit(camera, (float)(target - spin->applied), 0.0f);
	spin->applied = target;

	/* Succeeded: the camera shows the spin's current angle. */
	return;
}

/*
 * Leaves the time the window was not seen out of the spin: both of its
 * clocks move on by it, so the model turns on from where it stopped and
 * the frame figures do not count the rest.
 */
static void
main_spin_resume(
	struct main_spin *spin,
	const struct timespec *suspended_at)
{
	struct timespec now;
	struct timespec rest;

	/* A spin not begun has no clock to move. */
	if (spin->started == 0)
		return;

	/* How long the rest was; its nanoseconds may be negative. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	rest.tv_sec = now.tv_sec - suspended_at->tv_sec;
	rest.tv_nsec = now.tv_nsec - suspended_at->tv_nsec;

	/* The turn's clock and the last frame's time go on by it. */
	main_time_add(&spin->start, &rest);
	main_time_add(&spin->last, &rest);

	/* Succeeded: the spin has not moved while the window was not seen. */
	return;
}

/* Adds a span to a time, keeping the nanoseconds within one second. */
static void
main_time_add(
	struct timespec *time,
	const struct timespec *span)
{
	/* Each field by its own. */
	time->tv_sec += span->tv_sec;
	time->tv_nsec += span->tv_nsec;

	/* A second carried or borrowed. */
	if (time->tv_nsec >= 1000000000L) {
		time->tv_nsec -= 1000000000L;
		time->tv_sec++;
	} else if (time->tv_nsec < 0L) {
		time->tv_nsec += 1000000000L;
		time->tv_sec--;
	}

	/* Succeeded: the time is a well-formed one again. */
	return;
}

/*
 * Counts one presented spinning frame and reports the frame rate.
 *
 * Logs MVIEW FPS once per whole second and MVIEW SPIN at the end.  Returns
 * nonzero once the spin has lasted its duration.
 */
static int
main_spin_presented(
	struct main_spin *spin,
	const char *token,
	uint32_t duration)
{
	struct timespec now;
	double interval;
	double elapsed;
	uint32_t second;

	/* The time since the previous presented frame feeds the frame-time figures. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	interval = 1000.0 * main_seconds(&spin->last, &now);
	spin->last = now;
	if (spin->frames != 0U) {
		spin->total += interval;
		if (interval < spin->shortest)
			spin->shortest = interval;
		if (interval > spin->longest)
			spin->longest = interval;
		if (spin->frames >= 2U && interval >= MAIN_HITCH_MS) {
			/* A long gap past the start: each of the first few named, all counted. */
			spin->hitches++;
			if (spin->hitches <= MAIN_HITCH_LINES)
				printf("MVIEW HITCH run=%s frame=%u ms=%.2f\n", token, spin->frames, interval);
		}
	}

	spin->frames++;

	/* A new whole second reports how many frames the last one presented. */
	elapsed = main_seconds(&spin->start, &now);
	second = (uint32_t)elapsed;
	if (second != spin->second) {
		printf("MVIEW FPS run=%s second=%u frames=%u\n", token, spin->second + 1U, spin->second_frames);
		fflush(stdout);
		spin->second = second;
		spin->second_frames = 0U;
	}

	spin->second_frames++;

	/* The spin goes on until its duration has passed. */
	if (elapsed < (double)duration)
		return 0;

	/* The summary: frames, time, average rate and the frame-time spread. */
	printf(
		"MVIEW SPIN run=%s frames=%u seconds=%.3f fps=%.2f frame_ms_min=%.2f frame_ms_avg=%.2f frame_ms_max=%.2f\n",
		token,
		spin->frames,
		elapsed,
		(double)(spin->frames - 1U) / elapsed,
		spin->shortest,
		spin->frames > 1U ? spin->total / (double)(spin->frames - 1U) : 0.0,
		spin->longest);
	printf("MVIEW HITCHES run=%s hitches=%u\n", token, spin->hitches);
	fflush(stdout);

	/* The spin is over. */
	return 1;
}

/* Logs the device the renderer chose and the colour and depth formats it took. */
static void
main_device_log(
	const char *token,
	const struct mview_renderer *renderer)
{
	/* One line, for the harness. */
	printf("MVIEW DEVICE run=%s name=%s format=%u depth=%u\n", token, renderer->device_name, (unsigned)renderer->format, (unsigned)renderer->depth_format);
	fflush(stdout);

	/* Succeeded: the line is written. */
	return;
}

/*
 * Draws an offscreen run: the first view framed as a window of --size
 * would be (--zoom times nearer, centred on the --look pixel), --frames frames (one when none is asked), each waited for as
 * the windowed viewer waits; then reads the last frame back.  Prints the
 * frame times past the first frame (which pays for first-use costs), the
 * stages, and the picture's checksum.
 *
 * With --pitch the first view is tilted that many degrees.  With --shots
 * every frame is read back right after it is drawn and written to a file of
 * that directory, which the frame times then include.  With --turn the view
 * turns that many degrees about the vertical axis after each frame.  With
 * --first the run starts at the view that frame number has in a run drawing
 * every frame, and draws the rest (the files and lines carry the frame's
 * number in the whole run).
 */
static VkResult
main_offscreen(
	const struct main_options *options,
	const struct mview_model *model,
	struct main_animation *animation,
	struct mview_camera *camera,
	struct mview_renderer *renderer,
	uint32_t *completed)
{
	struct timespec first;
	struct timespec previous;
	struct timespec now;
	double gap;
	double shortest;
	double longest;
	double seconds;
	double dt;
	struct main_gpu gpu;
	const struct mview_bone_matrix *bones;
	char path[MVIEW_PATH_MAX];
	uint32_t frames;
	uint32_t skipped;
	uint32_t checksum;
	VkResult result;

	/* A device that cannot time the GPU's stages says so once, instead of printing times that are not there. */
	memset(&gpu, 0, sizeof(gpu));
	if (options->gpu_times && renderer->gpu_unsupported) {
		printf("MVIEW GPU run=%s unsupported timestamp_bits=%u\n", options->token, renderer->timestamp_bits);
		fflush(stdout);
	}

	/* The first view frames the whole model from the front. */
	mview_camera_fit(camera, model->minimum, model->maximum, renderer->extent.width, renderer->extent.height);
	if (options->look_set)
		mview_camera_pan(camera, 0.5f * (float)renderer->extent.width - (float)options->look_x,
				 0.5f * (float)renderer->extent.height - (float)options->look_y, renderer->extent.height);
	camera->distance /= (float)options->zoom;

	/* The first view looks down (or up) by the asked angle. */
	if (options->pitch != 0.0f)
		mview_camera_orbit(camera, 0.0f, options->pitch);

	/* Advances view and animation through any skipped frames so --first matches a full run. */
	for (skipped = 0U; skipped < options->first; skipped++) {
		if (options->turn != 0.0f)
			mview_camera_orbit(camera, options->turn, 0.0f);
		if (animation != NULL && (animation->rig->version != 1U || animation->tour != 0)) {
			dt = skipped == 0U ? 0.0 : 1.0 / (double)options->fps;
			main_anim_step(animation, dt);
		}
	}
	frames = (options->frames != 0U ? options->frames : 1U) - options->first;

	/* Draws the frames, timing each one past the first. */
	shortest = 0.0;
	longest = 0.0;
	memset(&first, 0, sizeof(first));
	memset(&previous, 0, sizeof(previous));
	for (*completed = 0U; *completed < frames; (*completed)++) {
		/* The stages count from the second frame on. */
		if (*completed == 1U) {
			memset(renderer->stage_cycles, 0, sizeof(renderer->stage_cycles));
			renderer->stage_frames = 0U;
			mview_renderer_span(renderer, 0);
		}

		/* Offscreen animation derives time deterministically from the global frame number. */
		bones = NULL;
		if (animation != NULL) {
			if (animation->rig->version == 1U && animation->tour == 0) {
				seconds = (double)(options->first + *completed) / (double)options->fps;
				mview_rig_sample(animation->rig, animation->clip_index, seconds, animation->pose);
			} else {
				dt = (options->first + *completed) == 0U ? 0.0 : 1.0 / (double)options->fps;
				main_anim_step(animation, dt);
			}
			bones = animation->pose;
		}

		result = mview_renderer_draw(renderer, model, camera, bones);
		if (result != VK_SUCCESS)
			return result;

		/* The time between frame ends, past the first. */
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (*completed == 0U) {
			first = now;
			main_frame_log(options->token, 1U, camera);
		} else {
			gap = 1000.0 * main_seconds(&previous, &now);
			if (*completed == 1U || gap < shortest)
				shortest = gap;
			if (gap > longest)
				longest = gap;
		}
		previous = now;

		/* The GPU's own time for the frame's stages. */
		main_gpu_frame(options, renderer, options->first + *completed, *completed >= 1U, &gpu);

		/* Writes the frame just drawn to its own file, noting the yaw it was drawn at. */
		if (options->shots != NULL) {
			snprintf(path, sizeof(path), "%s/mview-%04u.ppm", options->shots, options->first + *completed);
			result = mview_renderer_read(renderer, path, &checksum);
			if (result != VK_SUCCESS)
				return result;
			printf("MVIEW SHOTS run=%s frame=%u yaw=%.3f checksum=%08x file=%s\n", options->token, options->first + *completed, camera->yaw, checksum, path);
			fflush(stdout);
		}

		/* Turns the view for the next frame. */
		if (options->turn != 0.0f)
			mview_camera_orbit(camera, options->turn, 0.0f);
	}

	/* The rate over the frames after the first. */
	if (frames > 1U) {
		mview_renderer_span(renderer, 1);
		printf("MVIEW OFFSCREEN run=%s size=%ux%u copies=%u frames=%u fps=%.2f ms=%.2f min=%.2f max=%.2f\n",
		    options->token, renderer->extent.width, renderer->extent.height, options->copies, frames - 1U,
		    (double)(frames - 1U) / main_seconds(&first, &previous),
		    1000.0 * main_seconds(&first, &previous) / (double)(frames - 1U), shortest, longest);
		mview_renderer_report_stages(renderer, options->token, main_seconds(&first, &previous));
	}

	/* The GPU's time per frame over the frames after the first. */
	main_gpu_report(options, &gpu);

	/* Reads the last frame back, into the file when asked. */
	result = mview_renderer_read(renderer, options->shot, &checksum);
	if (result != VK_SUCCESS)
		return result;
	printf("MVIEW SHOT run=%s size=%ux%u checksum=%08x file=%s\n", options->token, renderer->extent.width, renderer->extent.height,
	    checksum, options->shot != NULL ? options->shot : "-");
	fflush(stdout);

	/* Succeeded: the frames were drawn and the last one read. */
	return VK_SUCCESS;
}

/*
 * Prints the GPU's time for the stages of the frame just drawn (--gpu-times)
 * and, when the frame is counted, adds it to the sums, least and most of the
 * run.  Nothing happens when the stamps are off or their results are not
 * there.
 */
static void
main_gpu_frame(
	const struct main_options *options,
	struct mview_renderer *renderer,
	uint32_t frame,
	int counted,
	struct main_gpu *gpu)
{
	double value[MAIN_GPU_STAGES];
	unsigned stage;

	/* The stages of the frame, then their total. */
	if (!options->gpu_times || mview_renderer_gpu_times(renderer, &value[0], &value[1], &value[2]) != 0)
		return;
	value[3] = value[0] + value[1] + value[2];
	printf("MVIEW GPU run=%s frame=%u clear_ms=%.3f draw_ms=%.3f end_ms=%.3f total_ms=%.3f\n", options->token, frame,
	       value[0], value[1], value[2], value[3]);

	/* The frames past the first count toward the summary. */
	if (counted) {
		for (stage = 0U; stage < MAIN_GPU_STAGES; stage++) {
			gpu->sum[stage] += value[stage];
			if (gpu->frames == 0U || value[stage] < gpu->least[stage])
				gpu->least[stage] = value[stage];
			if (value[stage] > gpu->most[stage])
				gpu->most[stage] = value[stage];
		}
		gpu->frames++;
	}
	fflush(stdout);

	/* Succeeded: the frame's times are printed. */
	return;
}

/* Prints the GPU's time per frame over the frames counted (--gpu-times); nothing when none was counted. */
static void
main_gpu_report(
	const struct main_options *options,
	const struct main_gpu *gpu)
{
	static const char *const names[MAIN_GPU_STAGES] = { "clear", "draw", "end", "total" };
	unsigned stage;

	/* No frame was counted. */
	if (gpu->frames == 0U)
		return;

	/* One line: the average, least and most of each stage. */
	printf("MVIEW GPU SUMMARY run=%s frames=%u", options->token, gpu->frames);
	for (stage = 0U; stage < MAIN_GPU_STAGES; stage++)
		printf(" %s_avg=%.3f %s_min=%.3f %s_max=%.3f", names[stage], gpu->sum[stage] / (double)gpu->frames, names[stage], gpu->least[stage], names[stage], gpu->most[stage]);
	printf("\n");
	fflush(stdout);

	/* Succeeded: the summary is printed. */
	return;
}

/* Notes that the run was asked to end. */
static void
main_stop_signal(
	int number)
{
	/* The loop looks at the flag between frames. */
	(void)number;
	main_stop = 1;

	/* Succeeded: the flag is set. */
	return;
}

/*
 * Draws a direct run: the model turns about the vertical axis by the clock
 * (there is no input) and each frame is presented to the display, until
 * --frames frames, --timeout-s seconds or --spin seconds have passed, or a
 * signal ends the run.  Prints the frame times past the first frame (which
 * pays for first-use costs) and the stages, as an offscreen run does.
 */
static VkResult
main_direct(
	const struct main_options *options,
	const struct mview_model *model,
	struct main_animation *animation,
	struct mview_camera *camera,
	struct mview_renderer *renderer,
	uint32_t *completed,
	const char **reason)
{
	struct main_spin spin;
	struct timespec start;
	struct timespec anim_last;
	struct timespec first;
	struct timespec previous;
	struct timespec now;
	double gap;
	double shortest;
	double longest;
	double dt;
	struct main_gpu gpu;
	const struct mview_bone_matrix *bones;
	uint32_t stale;
	int anim_started;
	int done;
	VkResult result;

	/* A device that cannot time the GPU's stages says so once, instead of printing times that are not there. */
	memset(&gpu, 0, sizeof(gpu));
	if (options->gpu_times && renderer->gpu_unsupported) {
		printf("MVIEW GPU run=%s unsupported timestamp_bits=%u\n", options->token, renderer->timestamp_bits);
		fflush(stdout);
	}

	/* The first view frames the whole model from the front, as the window of the display's size. */
	mview_camera_fit(camera, model->minimum, model->maximum, renderer->extent.width, renderer->extent.height);

	/* A signal asks the run to end between frames, so the display is given back. */
	main_stop = 0;
	signal(SIGINT, main_stop_signal);
	signal(SIGTERM, main_stop_signal);

	/* Draws until a bound is reached. */
	clock_gettime(CLOCK_MONOTONIC, &start);
	memset(&spin, 0, sizeof(spin));
	memset(&anim_last, 0, sizeof(anim_last));
	memset(&first, 0, sizeof(first));
	memset(&previous, 0, sizeof(previous));
	shortest = 0.0;
	longest = 0.0;
	stale = 0U;
	anim_started = 0;
	done = 0;
	*completed = 0U;
	*reason = "quit";
	while (done == 0) {
		/* A signal or the deadline ends the run normally. */
		if (main_stop != 0) {
			*reason = "signal";
			break;
		}
		if (main_expired(&start, options->timeout) != 0) {
			*reason = "timeout";
			break;
		}

		/* The stages count from the second frame on. */
		if (*completed == 1U) {
			memset(renderer->stage_cycles, 0, sizeof(renderer->stage_cycles));
			renderer->stage_frames = 0U;
			mview_renderer_span(renderer, 0);
		}

		/* The model turns to where the clock puts it, and animates from the same monotonic clock when active. */
		main_spin_turn(&spin, camera);
		bones = NULL;
		if (animation != NULL) {
			clock_gettime(CLOCK_MONOTONIC, &now);
			if (anim_started == 0) {
				anim_last = now;
				anim_started = 1;
				dt = 0.0;
			} else {
				dt = main_seconds(&anim_last, &now);
				anim_last = now;
				if (dt > MAIN_DT_MAX)
					dt = MAIN_DT_MAX;
			}
			main_anim_step(animation, dt);
			bones = animation->pose;
		}
		result = mview_renderer_draw(renderer, model, camera, bones);

		/* A chain the display no longer takes is replaced, a bounded number of times. */
		if (result == VK_ERROR_OUT_OF_DATE_KHR) {
			stale++;
			if (stale > MAIN_RECREATE_LIMIT)
				return result;
			result = mview_renderer_recreate(renderer, renderer->extent.width, renderer->extent.height);
			if (result != VK_SUCCESS)
				return result;
			continue;
		}
		if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
			return result;
		stale = 0U;

		/* The time between frame ends, past the first. */
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (*completed == 0U) {
			first = now;
			main_frame_log(options->token, 1U, camera);
		} else {
			gap = 1000.0 * main_seconds(&previous, &now);
			if (*completed == 1U || gap < shortest)
				shortest = gap;
			if (gap > longest)
				longest = gap;
		}
		previous = now;

		/* The GPU's own time for the frame's stages. */
		main_gpu_frame(options, renderer, *completed, *completed >= 1U, &gpu);
		(*completed)++;

		/* A frame count ends the run once reached. */
		if (options->frames != 0U && *completed >= options->frames) {
			*reason = "frames";
			done = 1;
		}

		/* The spin counts the frame, reports the rate each second and ends once its time is up. */
		if (options->spin != 0U && main_spin_presented(&spin, options->token, options->spin) != 0) {
			*reason = "spin";
			done = 1;
		}
	}

	/* The rate over the frames after the first. */
	if (*completed > 1U) {
		mview_renderer_span(renderer, 1);
		printf("MVIEW DIRECT run=%s size=%ux%u copies=%u frames=%u fps=%.2f ms=%.2f min=%.2f max=%.2f\n",
		    options->token, renderer->extent.width, renderer->extent.height, options->copies, *completed - 1U,
		    (double)(*completed - 1U) / main_seconds(&first, &previous),
		    1000.0 * main_seconds(&first, &previous) / (double)(*completed - 1U), shortest, longest);
		mview_renderer_report_stages(renderer, options->token, main_seconds(&first, &previous));
		fflush(stdout);
	}

	/* The GPU's time per frame over the frames after the first. */
	main_gpu_report(options, &gpu);

	/* Succeeded: the frames were drawn and presented. */
	return VK_SUCCESS;
}
