/* -*- tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Main code for Keiland
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

/*
 * The window is a libkeiland window that the Vulkan renderer draws into.
 *
 * Only the window and the frame loop are made so far: the window is opened,
 * each frame runs the program's update and render callbacks, and closing
 * the window ends the loop.  The keys, the pointer, touch, full screen,
 * video, the frame pacing and the save directory are not done yet, and the
 * functions for them say so by what they return.
 */

#include <strato/strato.h>

#include "vkrender.h"
#include "stdfile.h"

#include <keiland/keiland.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest wait for the window's events between two frames, in milliseconds. */
#define KLMAIN_FRAME_MS		16

/* The program's arguments, read by the program above. */
int hal_argc;
char **hal_argv;

/* The program's entry point for starting, set by HAL_DEFINE_MAIN(). */
HAL_DLL
bool
(*hal_bootstrap_ptr)(
	char **title,
	int *width,
	int *height,
	struct hal_callback *callback);

/* The callbacks the program gave. */
static struct hal_callback callback;

/* The window and what the program asked of it. */
static struct kl_window *window;
static char *window_title;
static int screen_width;
static int screen_height;

static int open_window(const char *program);
static int open_renderer(void);
static void run_game_loop(void);
static bool take_events(void);
static int create_surface(void *context, VkInstance instance, VkSurfaceKHR *surface);
static void log_line(const char *format, va_list arguments);

/*
 * Runs the program in a window until it ends or the window is closed.
 */
HAL_DLL
int
hal_main(
	int argc,
	char *argv[])
{
	const char *program;
	int error;

	hal_argc = argc;
	hal_argv = argv;

	/* A program run without its name is called after the library. */
	program = "strato";
	if (argc > 0)
		program = argv[0];

	/* The files the program reads. */
	if (!init_file())
		return 1;

	/* The program names its title, its size and its callbacks. */
	if (hal_bootstrap_ptr == NULL || !hal_bootstrap_ptr(&window_title, &screen_width, &screen_height, &callback)) {
		cleanup_file();
		return 1;
	}

	/* The window and the renderer that draws into it. */
	error = open_window(program);
	if (error != 0) {
		cleanup_file();
		return 1;
	}

	error = open_renderer();
	if (error != 0) {
		kl_window_close(window);
		window = NULL;
		cleanup_file();
		return 1;
	}

	/* The program runs between its start and stop callbacks. */
	if (callback.on_start()) {
		run_game_loop();
		callback.on_stop();
		error = 0;
	} else {
		error = 1;
	}

	/* Releases what was made, the renderer before its window. */
	vulkan_cleanup();
	kl_window_close(window);
	window = NULL;
	cleanup_file();

	/* Reports a program that did not start. */
	if (error != 0)
		return 1;

	/* Succeeded: the program ran until it ended. */
	return 0;
}

/*
 * Writes a line of the program's log.
 */
bool
hal_log_info(
	const char *s,
	...)
{
	va_list arguments;

	va_start(arguments, s);
	log_line(s, arguments);
	va_end(arguments);

	/* Succeeded: the line was written. */
	return true;
}

/*
 * Writes a warning to the program's log.
 */
bool
hal_log_warn(
	const char *s,
	...)
{
	va_list arguments;

	va_start(arguments, s);
	log_line(s, arguments);
	va_end(arguments);

	/* Succeeded: the line was written. */
	return true;
}

/*
 * Writes an error to the program's log.
 */
bool
hal_log_error(
	const char *s,
	...)
{
	va_list arguments;

	va_start(arguments, s);
	log_line(s, arguments);
	va_end(arguments);

	/* Succeeded: the line was written. */
	return true;
}

/*
 * Writes that memory ran out to the program's log.
 */
bool
hal_log_out_of_memory(void)
{
	fputs("Out of memory.\n", stderr);

	/* Succeeded: the line was written. */
	return true;
}

/*
 * Makes the save directory (not decided yet, so nothing is made).
 */
bool
make_save_directory(void)
{
	/* Nothing was made. */
	return false;
}

/*
 * Makes the path a file name stands for.
 */
char *
make_real_path(
	const char *fname)
{
	char *path;

	/* A name is taken as it is, from the current directory. */
	path = strdup(fname);
	if (path == NULL) {
		hal_log_out_of_memory();
		return NULL;
	}

	/* Succeeded: the caller frees the path. */
	return path;
}

/*
 * Starts a lap timer.
 */
void
hal_reset_lap_timer(
	uint64_t *origin)
{
	*origin = kl_clock_us() / 1000U;
}

/*
 * Returns the milliseconds since a lap timer was started.
 */
uint64_t
hal_get_lap_timer_millisec(
	uint64_t *origin)
{
	uint64_t now;

	now = kl_clock_us() / 1000U;

	/* The time passed since the origin. */
	return now - *origin;
}

/*
 * Tells the renderer that an image's pixels changed.
 */
void
hal_notify_image_update(
	struct hal_image *img)
{
	vulkan_notify_image_update(img);
}

/*
 * Tells the renderer that an image is going away.
 */
void
hal_notify_image_free(
	struct hal_image *img)
{
	vulkan_notify_image_free(img);
}

/*
 * Draws an image blended by its alpha.
 */
void
hal_render_image_normal(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	vulkan_render_image_normal(dst_left, dst_top, dst_width, dst_height, src_image, src_left, src_top, src_width, src_height, alpha);
}

/*
 * Draws an image added to the screen.
 */
void
hal_render_image_add(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	vulkan_render_image_add(dst_left, dst_top, dst_width, dst_height, src_image, src_left, src_top, src_width, src_height, alpha);
}

/*
 * Draws an image subtracted from the screen.
 */
void
hal_render_image_sub(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	vulkan_render_image_sub(dst_left, dst_top, dst_width, dst_height, src_image, src_left, src_top, src_width, src_height, alpha);
}

/*
 * Draws an image dimmed.
 */
void
hal_render_image_dim(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	vulkan_render_image_dim(dst_left, dst_top, dst_width, dst_height, src_image, src_left, src_top, src_width, src_height, alpha);
}

/*
 * Draws a rule transition.
 */
void
hal_render_image_rule(
	struct hal_image *src_image,
	struct hal_image *rule_image,
	int threshold)
{
	vulkan_render_image_rule(src_image, rule_image, threshold);
}

/*
 * Draws a melting transition.
 */
void
hal_render_image_melt(
	struct hal_image *src_image,
	struct hal_image *rule_image,
	int progress)
{
	vulkan_render_image_melt(src_image, rule_image, progress);
}

/*
 * Draws a cross fade of two images.
 */
void
hal_render_image_cross(
	struct hal_image *src1_image,
	struct hal_image *src2_image,
	float src1_left,
	float src1_top,
	float src2_left,
	float src2_top,
	int alpha)
{
	vulkan_render_image_cross(src1_image, src2_image, (int)src1_left, (int)src1_top, (int)src2_left, (int)src2_top, alpha);
}

/*
 * Draws an image blended by its alpha on four corners.
 */
void
hal_render_image_3d_normal(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	vulkan_render_image_3d_normal(x1, y1, x2, y2, x3, y3, x4, y4, src_image, src_left, src_top, src_width, src_height, alpha);
}

/*
 * Draws an image added to the screen on four corners.
 */
void
hal_render_image_3d_add(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	vulkan_render_image_3d_add(x1, y1, x2, y2, x3, y3, x4, y4, src_image, src_left, src_top, src_width, src_height, alpha);
}

/*
 * Draws an image subtracted from the screen on four corners.
 */
void
hal_render_image_3d_sub(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	vulkan_render_image_3d_sub(x1, y1, x2, y2, x3, y3, x4, y4, src_image, src_left, src_top, src_width, src_height, alpha);
}

/*
 * Draws an image dimmed on four corners.
 */
void
hal_render_image_3d_dim(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	vulkan_render_image_3d_dim(x1, y1, x2, y2, x3, y3, x4, y4, src_image, src_left, src_top, src_width, src_height, alpha);
}

/*
 * Draws a cross fade of two images on four corners.
 */
void
hal_render_image_3d_cross(
	struct hal_image *src1_image,
	struct hal_image *src2_image,
	float src1_x1,
	float src1_y1,
	float src1_x2,
	float src1_y2,
	float src1_x3,
	float src1_y3,
	float src1_x4,
	float src1_y4,
	float src2_x1,
	float src2_y1,
	float src2_x2,
	float src2_y2,
	float src2_x3,
	float src2_y3,
	float src2_x4,
	float src2_y4,
	int alpha)
{
	vulkan_render_image_3d_cross(src1_image, src2_image, src1_x1, src1_y1, src1_x2, src1_y2, src1_x3, src1_y3, src1_x4, src1_y4, src2_x1, src2_y1, src2_x2, src2_y2, src2_x3, src2_y3, src2_x4, src2_y4, alpha);
}

/*
 * Plays a video (no video is played yet).
 */
bool
hal_play_video(
	const char *fname,
	bool is_skippable)
{
	UNUSED_PARAMETER(is_skippable);

	hal_log_warn("Video is not played yet: %s", fname);

	/* The video has ended at once, so that the program goes on. */
	return true;
}

/*
 * Stops the video.
 */
void
hal_stop_video(void)
{
	/* No video is ever playing. */
}

/*
 * Returns whether a video is playing.
 */
bool
hal_is_video_playing(void)
{
	/* No video is ever playing. */
	return false;
}

/*
 * Returns whether the full screen can be taken (not yet).
 */
bool
hal_is_full_screen_supported(void)
{
	/* Not yet. */
	return false;
}

/*
 * Returns whether the window fills the screen.
 */
bool
hal_is_full_screen_mode(void)
{
	/* The window is never made to fill it yet. */
	return false;
}

/*
 * Fills the screen with the window (not yet).
 */
void
hal_enter_full_screen_mode(void)
{
}

/*
 * Returns the window from the full screen.
 */
void
hal_leave_full_screen_mode(void)
{
}

/*
 * Returns the language of the user (the locale is not read yet).
 */
const char *
hal_get_system_language(void)
{
	/* English until the locale is read. */
	return "en";
}

/*
 * Turns the continuous swipe of touch on or off (touch is not read yet).
 */
void
hal_set_continuous_swipe_enabled(
	bool is_enabled)
{
	UNUSED_PARAMETER(is_enabled);
}

/* Opens the window at the program's size, named after the program. */
static int
open_window(
	const char *program)
{
	struct kl_window_options options;
	const char *name;

	/* The application's name is the program's file name. */
	name = strrchr(program, '/');
	if (name != NULL)
		name++;
	else
		name = program;

	memset(&options, 0, sizeof(options));
	options.title = window_title;
	options.application = name;
	options.width = (uint32_t)screen_width;
	options.height = (uint32_t)screen_height;
	options.present = KL_PRESENT_NONE;
	window = kl_window_open(&options);
	if (window == NULL) {
		hal_log_error("Can't open a window.");
		return -1;
	}

	/* Succeeded: the window is open. */
	return 0;
}

/* Makes the renderer over the window. */
static int
open_renderer(void)
{
	struct vkrender_host host;
	const char *const *extensions;
	uint32_t extension_count;
	uint32_t width;
	uint32_t height;
	int error;

	error = kl_window_vulkan_extensions(&extensions, &extension_count);
	if (error != 0) {
		hal_log_error("Can't use Vulkan.");
		return error;
	}

	host.context = window;
	host.extensions = extensions;
	host.extension_count = extension_count;
	host.create_surface = create_surface;
	kl_window_size(window, &width, &height);
	error = vulkan_init(&host, screen_width, screen_height, (int)width, (int)height);
	if (error != 0) {
		hal_log_error("Can't initialize Vulkan (%s).", strerror(error));
		return error;
	}

	/* Succeeded: frames can be drawn. */
	return 0;
}

/* Runs frames until the program or the window ends them. */
static void
run_game_loop(void)
{
	int error;

	/* One frame a turn; the frames are not paced yet. */
	for (;;) {
		if (kl_window_dispatch(window, KLMAIN_FRAME_MS) != 0) {
			hal_log_error("The display connection ended.");
			break;
		}

		if (!take_events())
			break;

		/* The program's turn. */
		if (!callback.on_update())
			break;

		error = vulkan_begin();
		if (error != 0) {
			hal_log_error("Can't draw (%s).", strerror(error));
			break;
		}

		callback.on_render();
		error = vulkan_end();
		if (error != 0) {
			hal_log_error("Can't draw (%s).", strerror(error));
			break;
		}
	}
}

/* Takes the window's events; returns false when the window is closed. */
static bool
take_events(void)
{
	struct kl_window_event event;
	uint32_t width;
	uint32_t height;
	bool open;

	/* Every event queued since the frame before. */
	open = true;
	while (kl_window_take(window, &event) != 0) {
		if (event.kind == KL_WINDOW_CLOSE)
			open = false;

		/* A new size is drawn at, filled by the screen. */
		if (event.kind == KL_WINDOW_RESIZE) {
			kl_window_size(window, &width, &height);
			(void)vulkan_resize((int)width, (int)height);
			vulkan_set_viewport(0, 0, (int)width, (int)height);
		}
	}

	/* Whether the window stays open. */
	return open;
}

/* Makes the window's Vulkan surface for the renderer. */
static int
create_surface(
	void *context,
	VkInstance instance,
	VkSurfaceKHR *surface)
{
	int error;

	error = kl_window_vulkan_surface(context, instance, surface);
	if (error != 0)
		return error;

	/* Succeeded: the renderer owns the surface. */
	return 0;
}

/* Writes one line of the log. */
static void
log_line(
	const char *format,
	va_list arguments)
{
	vfprintf(stderr, format, arguments);
	fputc('\n', stderr);
}
