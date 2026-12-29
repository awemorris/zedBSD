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
 * The window is a libkeiland window that the Vulkan renderer draws into, and
 * its input goes to the program's callbacks.
 *
 * Coordinates: the program draws at its own screen size; the window shows it
 * with its aspect ratio kept, and the pointer's places are turned back into
 * the screen's.
 *
 * Pacing: while frames are shown and the window is visible, the present of
 * the swapchain paces the loop, so it only takes the events that wait.  A
 * frame that was not presented, a window whose frames the compositor takes
 * slowly, or a screen faster than 60 Hz is paced by the clock at 1/60 s.
 *
 * Video is not played yet.  Save files and log.txt are written under a
 * writable save directory in the game folder or in the user's data directory.
 */

#include <strato/strato.h>

#include "vkrender.h"
#include "klsound.h"
#include "stdfile.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* A frame's time at 60 frames a second, in microseconds. */
#define KLMAIN_FRAME_US		16667U

/* A present or an acquire this long means the frames are not shown (100 ms). */
#define KLMAIN_HIDDEN_US	100000U

/* A present this quick means the frames are shown again (50 ms). */
#define KLMAIN_VISIBLE_US	50000U

/* A screen faster than this (66 Hz, in millihertz) is paced down to 60. */
#define KLMAIN_FAST_MHZ		66000

/* The scrolled distance of one notch of the wheel, in pixels at 100 %. */
#define KLMAIN_WHEEL_STEP	60.0

/*
 * The touch's distances in pixels at 100 %: a move down shorter than
 * SWIPE_STEP scrolls while the continuous swipe is on; a lift SWIPE_END
 * below or above where the finger went down is a swipe; one within
 * CLICK_SLOP of it is a tap.
 */
#define KLMAIN_SWIPE_STEP	30
#define KLMAIN_SWIPE_END	50
#define KLMAIN_CLICK_SLOP	10

/* What the next frame's wait is reckoned from. */
struct klmain_pace {
	uint64_t due_us;	/* when the last frame was due to start */
	bool hidden;		/* the compositor takes the frames slowly */
};

/* The scrolling of a touch pad not yet turned into notches. */
struct klmain_wheel {
	double rest;		/* pixels at 100 % */
	int direction;		/* the sign of the last scroll, 0 before the first */
};

/* The fingers on the window, and the path of the first of them. */
struct klmain_touch {
	int fingers;		/* down now */
	int most;		/* the most down at once */
	int32_t first;		/* the finger followed */
	bool first_down;
	int start_x;
	int start_y;
	int last_x;
	int last_y;
};

/* What a touch's event means to the program. */
enum klmain_gesture_kind {
	KLMAIN_GESTURE_NONE,
	KLMAIN_GESTURE_PRESS,		/* the first finger went down */
	KLMAIN_GESTURE_MOVE,
	KLMAIN_GESTURE_WHEEL,		/* a short move down while the continuous swipe is on */
	KLMAIN_GESTURE_SWIPE_DOWN,
	KLMAIN_GESTURE_SWIPE_UP,
	KLMAIN_GESTURE_CLICK_LEFT,	/* a tap of one finger */
	KLMAIN_GESTURE_CLICK_RIGHT,	/* a tap of two fingers */
	KLMAIN_GESTURE_CANCEL
};

/* A gesture: its kind, its place in the window's pixels and its wheel's distance. */
struct klmain_gesture {
	enum klmain_gesture_kind kind;
	int x;
	int y;
	int wheel;
};

/* A language's code and the start of the locale names that stand for it. */
struct klmain_language {
	const char *locale;
	const char *code;
};

/* The program's arguments, read by the program above. */
int hal_argc;
char **hal_argv;

/* Exit status returned when hal_bootstrap_ptr returns false. */
int hal_exit_status = 1;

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

/* Where the screen is drawn in the window, and the screen's pixels for one of the window's. */
static int viewport_x;
static int viewport_y;
static float mouse_scale = 1.0f;

/* The pointer's last place on the screen, and the keys and buttons held. */
static int mouse_x;
static int mouse_y;
static uint64_t held_keys[2];
static unsigned held_buttons;

/* The scrolling under way and this frame's notches (up is positive). */
static struct klmain_wheel wheel;
static int frame_wheel;

/* The fingers, and whether a short swipe down scrolls. */
static struct klmain_touch touch;
static bool continuous_swipe;

/* The user's language. */
static const char *language = "en";

/*
 * Save-area directory state: save_dir_path holds the chosen directory path
 * (NULL when no HOME or XDG_DATA_HOME is valid and no writable ./save exists),
 * save_fd holds an O_CLOEXEC directory descriptor for openat(), and log_fp
 * writes log.txt opened through the same save-file open path.
 */
static int save_fd = -1;
static char *save_dir_path;
static bool paths_decided;
static FILE *log_fp;
static bool log_opening;
static bool log_disabled;

/* The languages by the start of their locale's name, the longer names first. */
static const struct klmain_language languages[] = {
	{ "en_AU", "en-au" },
	{ "en_GB", "en-gb" },
	{ "en_NZ", "en-nz" },
	{ "en_US", "en-us" },
	{ "en", "en" },
	{ "fr_CA", "fr-ca" },
	{ "fr", "fr" },
	{ "es_ES", "es" },
	{ "es", "es-la" },
	{ "zh_TW", "zh-tw" },
	{ "zh_HK", "zh-tw" },
	{ "zh", "zh-cn" },
	{ "ja", "ja" },
	{ "de", "de" },
	{ "it", "it" },
	{ "el", "el" },
	{ "ru", "ru" },
	{ "ko", "ko" }
};

static void prepare_arguments(int argc, char **argv);
static void init_locale(void);
static const char *language_of(const char *locale);
static int open_window(const char *program);
static int open_renderer(void);
static void update_viewport(void);
static void run_game_loop(void);
static uint32_t pace_wait(struct klmain_pace *pace, const struct vkrender_frame *last, int32_t refresh, uint64_t now_us);
static int wait_until(uint64_t due_us, bool *open);
static bool take_events(void);
static void give_wheel(void);
static void take_key(const struct kl_window_event *event);
static void take_button(const struct kl_window_event *event);
static void take_touch(const struct kl_window_event *event);
static void apply_gesture(const struct klmain_gesture *gesture);
static void release_held(void);
static void to_screen(double x, double y, int *screen_x, int *screen_y);
static int wheel_steps(struct klmain_wheel *state, double dy, unsigned source, unsigned scale);
static void wheel_reset(struct klmain_wheel *state);
static void touch_step(struct klmain_touch *state, const struct kl_window_event *event, unsigned scale, bool continuous, struct klmain_gesture *gesture);
static int get_keycode(uint32_t code);
static int create_surface(void *context, VkInstance instance, VkSurfaceKHR *surface);
static const char *program_base_name(const char *program);
static uint32_t fnv1a_32(const char *text);
static const char *cwd_last_name(const char *cwd);
static bool resolve_fallback_save_dir(const char *program, char *out, size_t out_size);
static bool create_directory_parents(const char *path);
static bool reopen_save_directory_for_read(void);
static int open_save_parent_fd(const char *const *parts, size_t part_count, int *owned_fd);
static void open_log_file(void);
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
	bool sound;
	int error;

	hal_argc = argc;
	hal_argv = argv;
	hal_exit_status = 1;

	/* A program run without its name is called after the library. */
	program = "strato";
	if (argc > 0)
		program = argv[0];

	/* A game named on the command line is run from its directory. */
	prepare_arguments(argc, argv);

	init_locale();
	init_save_paths(program);

	/* The files the program reads. */
	if (!init_file()) {
		cleanup_save_paths();
		return 1;
	}

	/* The program names its title, its size and its callbacks. */
	if (hal_bootstrap_ptr == NULL || !hal_bootstrap_ptr(&window_title, &screen_width, &screen_height, &callback)) {
		cleanup_file();
		cleanup_save_paths();
		return hal_exit_status;
	}

	/* The program runs without sound if there is none. */
	sound = init_sound();
	if (!sound)
		hal_log_warn("Can't initialize sound.");

	/* The window and the renderer that draws into it. */
	error = open_window(program);
	if (error != 0) {
		cleanup_sound();
		cleanup_file();
		cleanup_save_paths();
		return 1;
	}

	error = open_renderer();
	if (error != 0) {
		kl_window_close(window);
		window = NULL;
		cleanup_sound();
		cleanup_file();
		cleanup_save_paths();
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

	/* Releases what was made, in the reverse order. */
	vulkan_cleanup();
	kl_window_close(window);
	window = NULL;
	cleanup_sound();
	cleanup_file();
	cleanup_save_paths();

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
 * Chooses the save directory once for the running process.
 *
 * Uses a writable non-symlink ./save directory when present, otherwise a
 * per-game directory under XDG_DATA_HOME or $HOME/.local/share.
 */
void
init_save_paths(
	const char *program)
{
	char cwd[PATH_MAX];
	char candidate[PATH_MAX];
	struct stat link_stat;
	bool save_was_symlink;
	int fd;
	int writable;
	int written;

	if (paths_decided)
		return;

	save_was_symlink = false;

	/* Check whether a real writable save directory already exists here. */
	fd = openat(AT_FDCWD, "save", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd >= 0) {
		writable = faccessat(fd, ".", W_OK, AT_EACCESS);
		if (writable == 0) {
			if (getcwd(cwd, sizeof(cwd)) != NULL) {
				if (strcmp(cwd, "/") == 0)
					written = snprintf(candidate, sizeof(candidate), "/save");
				else
					written = snprintf(candidate, sizeof(candidate), "%s/save", cwd);
				if (written > 0 && (size_t)written < sizeof(candidate))
					save_dir_path = strdup(candidate);
				else
					save_dir_path = strdup("save");
			} else {
				save_dir_path = strdup("save");
			}

			if (save_dir_path == NULL) {
				close(fd);
				hal_log_out_of_memory();
				paths_decided = true;
				return;
			}

			save_fd = fd;
			paths_decided = true;
			return;
		}

		close(fd);
	} else if (errno == ELOOP) {
		save_was_symlink = true;
	} else if (errno == ENOTDIR) {
		if (fstatat(AT_FDCWD, "save", &link_stat, AT_SYMLINK_NOFOLLOW) == 0 &&
		    S_ISLNK(link_stat.st_mode))
			save_was_symlink = true;
	}

	/* Fall back to the user's data directory when ./save cannot be used. */
	if (resolve_fallback_save_dir(program, candidate, sizeof(candidate))) {
		save_dir_path = strdup(candidate);
		if (save_dir_path == NULL)
			hal_log_out_of_memory();
	}

	paths_decided = true;

	/* Report ignored symlink or missing home environment after path state is ready. */
	if (save_was_symlink) {
		if (save_dir_path != NULL)
			hal_log_warn("Ignoring symlink \"save\"; using \"%s\".", save_dir_path);
		else
			hal_log_warn("Ignoring symlink \"save\"; no valid HOME or XDG_DATA_HOME.");
	} else if (save_dir_path == NULL) {
		hal_log_warn("No valid HOME or XDG_DATA_HOME; save writes are disabled.");
	}
}

/*
 * Closes the save-directory descriptor, log stream, and saved path string.
 */
void
cleanup_save_paths(void)
{
	if (log_fp != NULL) {
		fclose(log_fp);
		log_fp = NULL;
	}

	if (save_fd >= 0) {
		close(save_fd);
		save_fd = -1;
	}

	free(save_dir_path);
	save_dir_path = NULL;
	paths_decided = false;
	log_opening = false;
	log_disabled = false;
}

/*
 * Ensures the save directory exists on disk and keeps an open O_CLOEXEC fd.
 */
bool
make_save_directory(void)
{
	struct stat dir_stat;
	int fd;
	int status;

	if (!paths_decided)
		init_save_paths(hal_argc > 0 && hal_argv != NULL ? hal_argv[0] : "strato");

	if (save_dir_path == NULL)
		return false;

	/* Keep the existing descriptor while the directory still has a link. */
	if (save_fd >= 0) {
		status = fstat(save_fd, &dir_stat);
		if (status == 0 && dir_stat.st_nlink > 0)
			return true;
		close(save_fd);
		save_fd = -1;
	}

	/* Create parent directories as needed, then open without following a final symlink. */
	if (!create_directory_parents(save_dir_path))
		return false;

	fd = openat(AT_FDCWD, save_dir_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return false;

	save_fd = fd;

	/* Succeeded: save_fd points to the save directory. */
	return true;
}

/*
 * Opens a file for writing under the save directory using O_NOFOLLOW and O_CLOEXEC.
 */
int
open_save_write_fd(
	const char *const *parts,
	size_t part_count)
{
	struct stat dir_stat;
	struct stat file_stat;
	int attempt;
	int parent_fd;
	int owned_fd;
	int file_fd;
	int status;

	if (parts == NULL || part_count == 0U) {
		errno = EINVAL;
		return -1;
	}

	/* Retry once if the save directory itself was deleted while running. */
	for (attempt = 0; attempt < 2; attempt++) {
		if (!make_save_directory())
			return -1;

		parent_fd = open_save_parent_fd(parts, part_count, &owned_fd);
		if (parent_fd < 0) {
			if (attempt == 0 && errno == ENOENT) {
				status = fstat(save_fd, &dir_stat);
				if (status != 0 || dir_stat.st_nlink == 0) {
					close(save_fd);
					save_fd = -1;
					continue;
				}
			}
			return -1;
		}

		file_fd = openat(parent_fd,
				 parts[part_count - 1U],
				 O_WRONLY | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC,
				 0600);
		if (owned_fd >= 0)
			close(owned_fd);

		if (file_fd < 0) {
			if (attempt == 0 && errno == ENOENT && part_count == 1U) {
				close(save_fd);
				save_fd = -1;
				continue;
			}
			return -1;
		}

		/* Accept only unshared regular files before truncating. */
		status = fstat(file_fd, &file_stat);
		if (status != 0) {
			close(file_fd);
			return -1;
		}

		if (!S_ISREG(file_stat.st_mode)) {
			close(file_fd);
			errno = EINVAL;
			return -1;
		}

		if (file_stat.st_nlink > 1) {
			close(file_fd);
			errno = EMLINK;
			return -1;
		}

		status = ftruncate(file_fd, 0);
		if (status != 0) {
			close(file_fd);
			return -1;
		}

		/* Succeeded: caller wraps or closes file_fd. */
		return file_fd;
	}

	return -1;
}

/*
 * Opens an existing file for reading under the save directory without creating directories.
 */
int
open_save_read_fd(
	const char *const *parts,
	size_t part_count)
{
	struct stat dir_stat;
	struct stat file_stat;
	int attempt;
	int parent_fd;
	int owned_fd;
	int file_fd;
	int status;

	if (parts == NULL || part_count == 0U) {
		errno = EINVAL;
		return -1;
	}

	/* Reopen the save directory once if it was replaced while running. */
	for (attempt = 0; attempt < 2; attempt++) {
		if (!reopen_save_directory_for_read())
			return -1;

		parent_fd = open_save_parent_fd(parts, part_count, &owned_fd);
		if (parent_fd < 0) {
			if (attempt == 0 && errno == ENOENT) {
				status = fstat(save_fd, &dir_stat);
				if (status != 0 || dir_stat.st_nlink == 0) {
					close(save_fd);
					save_fd = -1;
					continue;
				}
			}
			return -1;
		}

		file_fd = openat(parent_fd,
				 parts[part_count - 1U],
				 O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
		if (owned_fd >= 0)
			close(owned_fd);

		if (file_fd < 0) {
			if (attempt == 0 && errno == ENOENT) {
				status = fstat(save_fd, &dir_stat);
				if (status != 0 || dir_stat.st_nlink == 0) {
					close(save_fd);
					save_fd = -1;
					continue;
				}
			}
			return -1;
		}

		status = fstat(file_fd, &file_stat);
		if (status != 0) {
			close(file_fd);
			return -1;
		}

		if (!S_ISREG(file_stat.st_mode)) {
			close(file_fd);
			errno = EINVAL;
			return -1;
		}

		/* Succeeded: caller wraps or closes file_fd. */
		return file_fd;
	}

	return -1;
}

/*
 * Unlinks a file under the save directory without following symlinks.
 */
bool
remove_save_at(
	const char *const *parts,
	size_t part_count)
{
	int parent_fd;
	int owned_fd;
	int status;

	if (parts == NULL || part_count == 0U)
		return false;

	if (!reopen_save_directory_for_read())
		return false;

	parent_fd = open_save_parent_fd(parts, part_count, &owned_fd);
	if (parent_fd < 0)
		return false;

	status = unlinkat(parent_fd, parts[part_count - 1U], 0);
	if (owned_fd >= 0)
		close(owned_fd);

	if (status != 0)
		return false;

	/* Succeeded: the save entry was removed. */
	return true;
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
 * Returns whether the full screen can be taken.
 */
bool
hal_is_full_screen_supported(void)
{
	/* The compositor gives it. */
	return true;
}

/*
 * Returns whether the window fills the screen.
 */
bool
hal_is_full_screen_mode(void)
{
	int fullscreen;

	if (window == NULL)
		return false;

	fullscreen = kl_window_fullscreen(window);

	/* What the compositor last configured. */
	return fullscreen != 0;
}

/*
 * Fills the screen with the window.
 */
void
hal_enter_full_screen_mode(void)
{
	if (window != NULL)
		kl_window_set_fullscreen(window, 1);
}

/*
 * Returns the window from the full screen.
 */
void
hal_leave_full_screen_mode(void)
{
	if (window != NULL)
		kl_window_set_fullscreen(window, 0);
}

/*
 * Returns the language of the user.
 */
const char *
hal_get_system_language(void)
{
	/* The language of the locale read at start. */
	return language;
}

/*
 * Turns the scrolling by a short swipe down on or off.
 */
void
hal_set_continuous_swipe_enabled(
	bool is_enabled)
{
	continuous_swipe = is_enabled;
}

/* Moves into the directory of a game named first among the arguments, and renames it to there. */
static void
prepare_arguments(
	int argc,
	char **argv)
{
	static char here[] = ".";
	struct stat status;
	char *path;
	char *slash;
	char *parent;
	int index;
	int result;

	/* The first argument that is not an option. */
	for (index = 1; index < argc; index++) {
		if (argv[index][0] != '-')
			break;
	}

	if (index >= argc)
		return;

	path = argv[index];
	result = stat(path, &status);
	if (result != 0)
		return;

	/* A directory is entered; the program then finds its default script there. */
	if (S_ISDIR(status.st_mode)) {
		result = chdir(path);
		if (result != 0) {
			hal_log_error("Can't enter %s.", path);
			return;
		}
		argv[index] = here;
		return;
	}

	/* A file's directory is entered and the file is named by its last name. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return;

	if (slash == path)
		parent = strdup("/");
	else
		parent = strndup(path, (size_t)(slash - path));
	if (parent == NULL) {
		hal_log_out_of_memory();
		return;
	}

	result = chdir(parent);
	if (result != 0)
		hal_log_error("Can't enter %s.", parent);
	else
		argv[index] = slash + 1;

	free(parent);
}

/* Takes the language from the locale the user set. */
static void
init_locale(void)
{
	const char *locale;

	/* The locale the library takes from the environment, or the variables themselves. */
	locale = setlocale(LC_MESSAGES, "");
	if (locale == NULL || locale[0] == '\0') {
		locale = getenv("LC_ALL");
		if (locale == NULL || locale[0] == '\0') {
			locale = getenv("LC_MESSAGES");
			if (locale == NULL || locale[0] == '\0')
				locale = getenv("LANG");
		}
	}

	language = language_of(locale);
}

/* Returns the code of the language a locale's name stands for; English for any other. */
static const char *
language_of(
	const char *locale)
{
	size_t index;
	int difference;

	if (locale == NULL)
		return "en";

	/* The first entry the name starts with. */
	for (index = 0; index < sizeof(languages) / sizeof(languages[0]); index++) {
		difference = strncmp(locale, languages[index].locale, strlen(languages[index].locale));
		if (difference == 0)
			return languages[index].code;
	}

	/* Any other locale. */
	return "en";
}

/* Opens the window at the program's size, named after the program. */
static int
open_window(
	const char *program)
{
	struct kl_window_options options;
	const char *name;
	int error;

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

	/*
	 * The game reads each key once, draws every part opaque, and needs only
	 * the pointer's latest place.  Each of these may be refused without harm.
	 */
	(void)kl_window_set_repeat(window, 0);
	(void)kl_window_set_content_type(window, KL_CONTENT_GAME);
	(void)kl_window_set_opaque(window, 1);
	(void)kl_window_set_pacing(window, KL_PACING_MOTION, 0U);

	/* The window is drawn at the screen's own pixels where the compositor tells its scale. */
	error = kl_window_follow_scale(window);
	if (error != 0 && error != ENOTSUP)
		hal_log_warn("Can't follow the screen's scale (%s).", strerror(error));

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

	update_viewport();

	/* Succeeded: frames can be drawn. */
	return 0;
}

/* Places the screen in the window with its aspect ratio kept. */
static void
update_viewport(void)
{
	uint32_t width;
	uint32_t height;
	float aspect;
	float use_width;
	float use_height;

	kl_window_size(window, &width, &height);
	(void)vulkan_resize((int)width, (int)height);

	/* A window of no size shows nothing. */
	if (width == 0U || height == 0U || screen_width <= 0 || screen_height <= 0)
		return;

	/* The screen's aspect ratio, filling the width first and the height if that does not fit. */
	aspect = (float)screen_height / (float)screen_width;
	use_width = (float)width;
	use_height = use_width * aspect;
	mouse_scale = (float)screen_width / (float)width;
	if (use_height > (float)height) {
		use_height = (float)height;
		use_width = use_height / aspect;
		mouse_scale = (float)screen_height / (float)height;
	}

	/* Centred. */
	viewport_x = (int)((((float)width - use_width) / 2.0f) + 0.5f);
	viewport_y = (int)((((float)height - use_height) / 2.0f) + 0.5f);
	vulkan_set_viewport(viewport_x, viewport_y, (int)use_width, (int)use_height);
}

/* Runs frames until the program or the window ends them. */
static void
run_game_loop(void)
{
	struct klmain_pace pace;
	struct vkrender_frame last;
	int32_t width;
	int32_t height;
	int32_t refresh;
	uint64_t now;
	uint32_t wait;
	bool open;
	int error;

	memset(&pace, 0, sizeof(pace));
	memset(&last, 0, sizeof(last));
	last.outcome = VKRENDER_SHOWN;

	/* One frame a turn, paced by the present or by the clock. */
	for (;;) {
		refresh = 0;
		error = kl_window_output_mode(window, &width, &height, &refresh);
		if (error != 0)
			refresh = 0;

		now = kl_clock_us();
		wait = pace_wait(&pace, &last, refresh, now);
		error = wait_until(now + wait, &open);
		if (error != 0) {
			hal_log_error("The display connection ended.");
			break;
		}
		if (!open)
			break;

		give_wheel();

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

		vulkan_frame_report(&last);
	}
}

/*
 * Returns how long to wait before the next frame starts, from what became of
 * the last one, the screen's refresh (millihertz, 0 when unknown) and the
 * time now.  0 lets the present of the next frame pace it.
 */
static uint32_t
pace_wait(
	struct klmain_pace *pace,
	const struct vkrender_frame *last,
	int32_t refresh,
	uint64_t now_us)
{
	uint64_t due;
	bool clocked;

	/* A slow acquire or present: the window is not shown. */
	if (last->timed_out || last->acquire_us > KLMAIN_HIDDEN_US || last->present_us > KLMAIN_HIDDEN_US)
		pace->hidden = true;
	else if (last->outcome == VKRENDER_SHOWN && last->present_us < KLMAIN_VISIBLE_US)
		pace->hidden = false;

	/* A frame that was not presented, a hidden window or a fast screen is timed by the clock. */
	clocked = pace->hidden || last->outcome != VKRENDER_SHOWN || refresh > KLMAIN_FAST_MHZ;
	if (!clocked) {
		pace->due_us = now_us;
		return 0U;
	}

	/* One frame's time after the last was due, or at once when already past it. */
	due = pace->due_us + KLMAIN_FRAME_US;
	if (due < now_us)
		due = now_us;
	pace->due_us = due;

	/* What is left of the frame's time. */
	return (uint32_t)(due - now_us);
}

/*
 * Reads the window's events and hands them to the program until the time
 * due.  libkeiland waits for nothing while an input is queued, so the events
 * of every read are taken before the next one waits.  open is cleared when
 * the window is closed, which also ends the wait.  Returns 0, or -1 when the
 * connection ended.
 */
static int
wait_until(
	uint64_t due_us,
	bool *open)
{
	uint64_t now;
	int timeout;
	int result;

	/* At least one read of what waits, then the rest of the time. */
	for (;;) {
		now = kl_clock_us();
		timeout = 0;
		if (now < due_us)
			timeout = (int)((due_us - now + 999U) / 1000U);

		result = kl_window_dispatch(window, timeout);
		if (result != 0)
			return -1;

		*open = take_events();
		if (!*open)
			break;

		now = kl_clock_us();
		if (now >= due_us)
			break;
	}

	/* Succeeded: the time is reached, or the window is closed. */
	return 0;
}

/* Takes the window's events; returns false when the window is closed. */
static bool
take_events(void)
{
	struct kl_window_event event;
	unsigned scale;
	bool open;
	int taken;
	int x;
	int y;

	/* Every event queued, in the order it came. */
	open = true;
	for (;;) {
		taken = kl_window_take(window, &event);
		if (taken == 0)
			break;

		/* Each kind goes to what it means to the program. */
		switch (event.kind) {
		case KL_WINDOW_CLOSE:
			open = false;
			break;
		case KL_WINDOW_RESIZE:
		case KL_WINDOW_SCALE:
			update_viewport();
			break;
		case KL_WINDOW_KEY:
			take_key(&event);
			break;
		case KL_WINDOW_FOCUS:
			/* The releases of what is held never come to a window that lost the focus. */
			if (!event.pressed)
				release_held();
			break;
		case KL_WINDOW_MOTION:
			to_screen(event.x, event.y, &x, &y);
			mouse_x = x;
			mouse_y = y;
			if (callback.on_mouse_move != NULL)
				callback.on_mouse_move(x, y);
			break;
		case KL_WINDOW_LEAVE:
			wheel_reset(&wheel);
			break;
		case KL_WINDOW_BUTTON:
			take_button(&event);
			break;
		case KL_WINDOW_AXIS:
			scale = kl_window_scale(window);
			frame_wheel += wheel_steps(&wheel, event.dy, event.axis_source, scale);
			break;
		case KL_WINDOW_AXIS_STOP:
			wheel_reset(&wheel);
			break;
		case KL_WINDOW_TOUCH_DOWN:
		case KL_WINDOW_TOUCH_MOTION:
		case KL_WINDOW_TOUCH_UP:
		case KL_WINDOW_TOUCH_CANCEL:
			take_touch(&event);
			break;
		default:
			break;
		}
	}

	/* Whether the window stays open. */
	return open;
}

/* Tells the program the notches scrolled since the last frame, once, since it keeps only the last value. */
static void
give_wheel(void)
{
	if (frame_wheel != 0 && callback.on_mouse_wheel != NULL)
		callback.on_mouse_wheel(frame_wheel, 0);
	frame_wheel = 0;
}

/* Gives a key to the program; Alt+Enter turns the full screen on and off. */
static void
take_key(
	const struct kl_window_event *event)
{
	bool full;
	int key;

	/* A key the program does not know is dropped. */
	key = get_keycode(event->code);
	if (key < 0 || event->repeated)
		return;

	if (event->pressed && key == HAL_KEY_RETURN && (event->modifiers & KL_MOD_ALT) != 0U) {
		full = hal_is_full_screen_mode();
		if (full)
			hal_leave_full_screen_mode();
		else
			hal_enter_full_screen_mode();
		return;
	}

	if (event->pressed) {
		held_keys[key / 64] |= (uint64_t)1 << (key % 64);
		if (callback.on_key_press != NULL)
			callback.on_key_press(key);
	} else {
		/* A key never given as pressed, or released when the focus went, is not released. */
		if ((held_keys[key / 64] & ((uint64_t)1 << (key % 64))) == 0U)
			return;
		held_keys[key / 64] &= ~((uint64_t)1 << (key % 64));
		if (callback.on_key_release != NULL)
			callback.on_key_release(key);
	}
}

/* Gives the left or the right button to the program. */
static void
take_button(
	const struct kl_window_event *event)
{
	int button;
	int x;
	int y;

	if (event->code == KL_BUTTON_LEFT)
		button = HAL_MOUSE_LEFT;
	else if (event->code == KL_BUTTON_RIGHT)
		button = HAL_MOUSE_RIGHT;
	else
		return;

	to_screen(event->x, event->y, &x, &y);
	mouse_x = x;
	mouse_y = y;
	if (event->pressed) {
		held_buttons |= 1U << button;
		if (callback.on_mouse_press != NULL)
			callback.on_mouse_press(button, x, y);
	} else {
		/* A button already released when the focus went is not released again. */
		if ((held_buttons & (1U << button)) == 0U)
			return;
		held_buttons &= ~(1U << button);
		if (callback.on_mouse_release != NULL)
			callback.on_mouse_release(button, x, y);
	}
}

/* Turns a finger's event into what it means to the program. */
static void
take_touch(
	const struct kl_window_event *event)
{
	struct klmain_gesture gesture;
	unsigned scale;

	scale = kl_window_scale(window);
	touch_step(&touch, event, scale, continuous_swipe, &gesture);
	apply_gesture(&gesture);
}

/* Calls the program's callbacks for a gesture. */
static void
apply_gesture(
	const struct klmain_gesture *gesture)
{
	int button;
	int x;
	int y;

	if (gesture->kind == KLMAIN_GESTURE_NONE)
		return;

	to_screen((double)gesture->x, (double)gesture->y, &x, &y);

	/* A lift that is not a press or a move takes the press of the first finger back. */
	switch (gesture->kind) {
	case KLMAIN_GESTURE_PRESS:
		if (callback.on_mouse_press != NULL)
			callback.on_mouse_press(HAL_MOUSE_LEFT, x, y);
		break;
	case KLMAIN_GESTURE_MOVE:
		if (callback.on_mouse_move != NULL)
			callback.on_mouse_move(x, y);
		break;
	case KLMAIN_GESTURE_WHEEL:
		frame_wheel += gesture->wheel;
		break;
	case KLMAIN_GESTURE_SWIPE_DOWN:
		if (callback.on_touch_cancel != NULL)
			callback.on_touch_cancel();
		if (callback.on_swipe_down != NULL)
			callback.on_swipe_down(0.0f, 0.0f);
		break;
	case KLMAIN_GESTURE_SWIPE_UP:
		if (callback.on_touch_cancel != NULL)
			callback.on_touch_cancel();
		if (callback.on_swipe_up != NULL)
			callback.on_swipe_up(0.0f, 0.0f);
		break;
	case KLMAIN_GESTURE_CLICK_LEFT:
	case KLMAIN_GESTURE_CLICK_RIGHT:
		button = HAL_MOUSE_LEFT;
		if (gesture->kind == KLMAIN_GESTURE_CLICK_RIGHT)
			button = HAL_MOUSE_RIGHT;
		if (callback.on_touch_cancel != NULL)
			callback.on_touch_cancel();
		if (callback.on_mouse_press != NULL)
			callback.on_mouse_press(button, x, y);
		if (callback.on_mouse_release != NULL)
			callback.on_mouse_release(button, x, y);
		break;
	case KLMAIN_GESTURE_CANCEL:
		if (callback.on_touch_cancel != NULL)
			callback.on_touch_cancel();
		break;
	default:
		break;
	}
}

/* Releases every key and button the program believes held, and drops the scrolling. */
static void
release_held(void)
{
	int key;
	int button;

	/* Each held key. */
	for (key = 0; key < HAL_KEY_MAX; key++) {
		if ((held_keys[key / 64] & ((uint64_t)1 << (key % 64))) == 0U)
			continue;
		if (callback.on_key_release != NULL)
			callback.on_key_release(key);
	}
	memset(held_keys, 0, sizeof(held_keys));

	/* Each held button, at the pointer's last place. */
	for (button = HAL_MOUSE_LEFT; button <= HAL_MOUSE_RIGHT; button++) {
		if ((held_buttons & (1U << button)) == 0U)
			continue;
		if (callback.on_mouse_release != NULL)
			callback.on_mouse_release(button, mouse_x, mouse_y);
	}
	held_buttons = 0U;

	wheel_reset(&wheel);
}

/* Turns a place in the window's pixels into a place of the screen. */
static void
to_screen(
	double x,
	double y,
	int *screen_x,
	int *screen_y)
{
	/* Rounded down, so that a place just left of or above the screen is negative. */
	*screen_x = (int)floor((x - (double)viewport_x) * (double)mouse_scale);
	*screen_y = (int)floor((y - (double)viewport_y) * (double)mouse_scale);
}

/*
 * Returns the notches one scroll event gives (up is positive, as the program
 * reads it): dy is the distance in the window's pixels (down is positive),
 * source a KL_AXIS_SOURCE_*, scale the window's in 96ths.  A wheel's event is
 * at least one notch; a touch pad's distances add up to notches.
 */
static int
wheel_steps(
	struct klmain_wheel *state,
	double dy,
	unsigned source,
	unsigned scale)
{
	double distance;
	int direction;
	int notches;

	/* A horizontal scroll comes as an event of its own with no distance down. */
	if (dy == 0.0)
		return 0;

	if (scale == 0U)
		scale = KL_SCALE_BASE;
	distance = dy * (double)KL_SCALE_BASE / (double)scale;

	/* A turn back starts a new count. */
	direction = 1;
	if (distance < 0.0)
		direction = -1;
	if (direction != state->direction)
		state->rest = 0.0;
	state->direction = direction;

	if (source == KL_AXIS_SOURCE_WHEEL) {
		notches = (int)(fabs(distance) / KLMAIN_WHEEL_STEP + 0.5);
		if (notches < 1)
			notches = 1;
		return -direction * notches;
	}

	state->rest += distance;
	notches = (int)(state->rest / KLMAIN_WHEEL_STEP);
	state->rest -= (double)notches * KLMAIN_WHEEL_STEP;

	/* Down is negative to the program. */
	return -notches;
}

/* Forgets the part of a notch scrolled so far. */
static void
wheel_reset(
	struct klmain_wheel *state)
{
	state->rest = 0.0;
	state->direction = 0;
}

/*
 * Follows the fingers: the first finger's presses and moves are the pointer's;
 * once every finger is up, the path of the first and the most fingers down
 * at once tell a swipe, a tap or nothing.
 */
static void
touch_step(
	struct klmain_touch *state,
	const struct kl_window_event *event,
	unsigned scale,
	bool continuous,
	struct klmain_gesture *gesture)
{
	int x;
	int y;
	int down;
	int step;
	int end;
	int slop;
	bool near;

	memset(gesture, 0, sizeof(*gesture));
	if (scale == 0U)
		scale = KL_SCALE_BASE;
	x = (int)event->x;
	y = (int)event->y;

	/* The fingers are counted on a press and a lift; the first one is followed. */
	switch (event->kind) {
	case KL_WINDOW_TOUCH_DOWN:
		state->fingers++;
		if (state->fingers > state->most)
			state->most = state->fingers;
		if (state->fingers != 1)
			return;
		state->most = 1;
		state->first = event->id;
		state->first_down = true;
		state->start_x = x;
		state->start_y = y;
		state->last_x = x;
		state->last_y = y;
		gesture->kind = KLMAIN_GESTURE_PRESS;
		break;
	case KL_WINDOW_TOUCH_MOTION:
		if (state->fingers == 0 || !state->first_down || event->id != state->first)
			return;
		down = y - state->last_y;
		state->last_x = x;
		state->last_y = y;
		gesture->kind = KLMAIN_GESTURE_MOVE;
		step = KLMAIN_SWIPE_STEP * (int)scale / (int)KL_SCALE_BASE;
		if (continuous && down > 0 && down < step) {
			gesture->kind = KLMAIN_GESTURE_WHEEL;
			gesture->wheel = down;
		}
		break;
	case KL_WINDOW_TOUCH_UP:
		/* A lift has no place; the last one of the finger is used. */
		if (state->fingers == 0)
			return;
		state->fingers--;
		if (event->id == state->first)
			state->first_down = false;
		if (state->fingers != 0)
			return;
		down = state->last_y - state->start_y;
		end = KLMAIN_SWIPE_END * (int)scale / (int)KL_SCALE_BASE;
		slop = KLMAIN_CLICK_SLOP * (int)scale / (int)KL_SCALE_BASE;
		near = abs(state->last_x - state->start_x) < slop && abs(down) < slop;
		gesture->kind = KLMAIN_GESTURE_CANCEL;
		if (down > end)
			gesture->kind = KLMAIN_GESTURE_SWIPE_DOWN;
		else if (down < -end)
			gesture->kind = KLMAIN_GESTURE_SWIPE_UP;
		else if (near && state->most == 1)
			gesture->kind = KLMAIN_GESTURE_CLICK_LEFT;
		else if (near && state->most == 2)
			gesture->kind = KLMAIN_GESTURE_CLICK_RIGHT;
		break;
	case KL_WINDOW_TOUCH_CANCEL:
		/* The compositor took the fingers back: one cancel for all of them. */
		if (state->fingers == 0)
			return;
		state->fingers = 0;
		state->first_down = false;
		gesture->kind = KLMAIN_GESTURE_CANCEL;
		break;
	default:
		return;
	}

	gesture->x = state->last_x;
	gesture->y = state->last_y;
}

/* Returns the program's code of an evdev key code, or -1 for a key it does not know. */
static int
get_keycode(
	uint32_t code)
{
	/* The numbers are the evdev codes of linux/input-event-codes.h. */
	switch (code) {
	case 1: return HAL_KEY_ESCAPE;
	case 28: return HAL_KEY_RETURN;
	case 96: return HAL_KEY_RETURN;
	case 57: return HAL_KEY_SPACE;
	case 15: return HAL_KEY_TAB;
	case 14: return HAL_KEY_BACKSPACE;
	case 111: return HAL_KEY_DELETE;
	case 102: return HAL_KEY_HOME;
	case 107: return HAL_KEY_END;
	case 104: return HAL_KEY_PAGEUP;
	case 109: return HAL_KEY_PAGEDOWN;
	case 42: return HAL_KEY_SHIFT;
	case 54: return HAL_KEY_SHIFT;
	case 29: return HAL_KEY_CONTROL;
	case 97: return HAL_KEY_CONTROL;
	case 56: return HAL_KEY_ALT;
	case 100: return HAL_KEY_ALT;
	case 108: return HAL_KEY_DOWN;
	case 103: return HAL_KEY_UP;
	case 105: return HAL_KEY_LEFT;
	case 106: return HAL_KEY_RIGHT;
	case 30: return HAL_KEY_A;
	case 48: return HAL_KEY_B;
	case 46: return HAL_KEY_C;
	case 32: return HAL_KEY_D;
	case 18: return HAL_KEY_E;
	case 33: return HAL_KEY_F;
	case 34: return HAL_KEY_G;
	case 35: return HAL_KEY_H;
	case 23: return HAL_KEY_I;
	case 36: return HAL_KEY_J;
	case 37: return HAL_KEY_K;
	case 38: return HAL_KEY_L;
	case 50: return HAL_KEY_M;
	case 49: return HAL_KEY_N;
	case 24: return HAL_KEY_O;
	case 25: return HAL_KEY_P;
	case 16: return HAL_KEY_Q;
	case 19: return HAL_KEY_R;
	case 31: return HAL_KEY_S;
	case 20: return HAL_KEY_T;
	case 22: return HAL_KEY_U;
	case 47: return HAL_KEY_V;
	case 17: return HAL_KEY_W;
	case 45: return HAL_KEY_X;
	case 21: return HAL_KEY_Y;
	case 44: return HAL_KEY_Z;
	case 2: return HAL_KEY_1;
	case 3: return HAL_KEY_2;
	case 4: return HAL_KEY_3;
	case 5: return HAL_KEY_4;
	case 6: return HAL_KEY_5;
	case 7: return HAL_KEY_6;
	case 8: return HAL_KEY_7;
	case 9: return HAL_KEY_8;
	case 10: return HAL_KEY_9;
	case 11: return HAL_KEY_0;
	case 59: return HAL_KEY_F1;
	case 60: return HAL_KEY_F2;
	case 61: return HAL_KEY_F3;
	case 62: return HAL_KEY_F4;
	case 63: return HAL_KEY_F5;
	case 64: return HAL_KEY_F6;
	case 65: return HAL_KEY_F7;
	case 66: return HAL_KEY_F8;
	case 67: return HAL_KEY_F9;
	case 68: return HAL_KEY_F10;
	case 87: return HAL_KEY_F11;
	case 88: return HAL_KEY_F12;
	default: break;
	}

	/* Not a key of the program's. */
	return -1;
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

/* Returns the final component of a program path, or "strato". */
static const char *
program_base_name(
	const char *program)
{
	const char *slash;
	const char *base;

	if (program == NULL || program[0] == '\0')
		return "strato";

	slash = strrchr(program, '/');
	if (slash != NULL)
		base = slash + 1;
	else
		base = program;

	if (base[0] == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0)
		return "strato";

	/* The executable name for the data subdirectory. */
	return base;
}

/* Computes the 32-bit FNV-1a hash of a NUL-terminated string. */
static uint32_t
fnv1a_32(
	const char *text)
{
	const unsigned char *cursor;
	uint32_t hash;

	hash = 0x811c9dc5U;

	/* Mix every byte of the absolute directory path. */
	for (cursor = (const unsigned char *)text; *cursor != '\0'; cursor++) {
		hash ^= (uint32_t)(*cursor);
		hash *= 0x01000193U;
	}

	return hash;
}

/* Returns the final directory name of an absolute working directory path. */
static const char *
cwd_last_name(
	const char *cwd)
{
	const char *slash;

	if (strcmp(cwd, "/") == 0)
		return "root";

	slash = strrchr(cwd, '/');
	if (slash == NULL || slash[1] == '\0')
		return "game";

	return slash + 1;
}

/* Builds the XDG_DATA_HOME or HOME fallback save directory path. */
static bool
resolve_fallback_save_dir(
	const char *program,
	char *out,
	size_t out_size)
{
	char cwd[PATH_MAX];
	char base[PATH_MAX];
	const char *xdg;
	const char *home;
	const char *prog_name;
	const char *dir_name;
	uint32_t hash;
	size_t len;
	int written;

	xdg = getenv("XDG_DATA_HOME");
	home = getenv("HOME");

	/* Accept XDG_DATA_HOME only when non-empty and absolute; otherwise require absolute HOME. */
	if (xdg != NULL && xdg[0] != '\0') {
		if (xdg[0] != '/') {
			if (home == NULL || home[0] != '/')
				return false;
			if (strcmp(home, "/") == 0)
				written = snprintf(base, sizeof(base), "/.local/share");
			else
				written = snprintf(base, sizeof(base), "%s/.local/share", home);
		} else {
			written = snprintf(base, sizeof(base), "%s", xdg);
		}
	} else if (home != NULL && home[0] == '/') {
		if (strcmp(home, "/") == 0)
			written = snprintf(base, sizeof(base), "/.local/share");
		else
			written = snprintf(base, sizeof(base), "%s/.local/share", home);
	} else {
		return false;
	}

	if (written < 0 || (size_t)written >= sizeof(base))
		return false;

	len = strlen(base);
	while (len > 1U && base[len - 1U] == '/') {
		base[len - 1U] = '\0';
		len--;
	}

	if (getcwd(cwd, sizeof(cwd)) == NULL)
		return false;

	prog_name = program_base_name(program);
	dir_name = cwd_last_name(cwd);
	hash = fnv1a_32(cwd);
	written = snprintf(out,
			   out_size,
			   "%s/%s/%s-%08x",
			   base,
			   prog_name,
			   dir_name,
			   (unsigned int)hash);
	if (written < 0 || (size_t)written >= out_size)
		return false;

	/* Succeeded: fallback save path fits within PATH_MAX. */
	return true;
}

/* Creates missing directory components from the root down with mode 0700. */
static bool
create_directory_parents(
	const char *path)
{
	char buffer[PATH_MAX];
	size_t length;
	size_t index;
	int status;

	length = strlen(path);
	if (length == 0U || length >= sizeof(buffer))
		return false;

	memcpy(buffer, path, length + 1U);
	while (length > 1U && buffer[length - 1U] == '/') {
		buffer[length - 1U] = '\0';
		length--;
	}

	/* Create each intermediate directory if absent. */
	for (index = 1U; index < length; index++) {
		if (buffer[index] != '/')
			continue;
		buffer[index] = '\0';
		status = mkdir(buffer, 0700);
		if (status != 0 && errno != EEXIST) {
			buffer[index] = '/';
			return false;
		}
		buffer[index] = '/';
	}

	status = mkdir(buffer, 0700);
	if (status != 0 && errno != EEXIST)
		return false;

	/* Succeeded: the full path exists. */
	return true;
}

/* Reopens the save directory for reading if needed, without creating it. */
static bool
reopen_save_directory_for_read(void)
{
	struct stat dir_stat;
	int fd;
	int status;

	if (!paths_decided)
		init_save_paths(hal_argc > 0 && hal_argv != NULL ? hal_argv[0] : "strato");

	if (save_dir_path == NULL)
		return false;

	if (save_fd >= 0) {
		status = fstat(save_fd, &dir_stat);
		if (status == 0 && dir_stat.st_nlink > 0)
			return true;
		close(save_fd);
		save_fd = -1;
	}

	fd = openat(AT_FDCWD, save_dir_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return false;

	save_fd = fd;

	/* Succeeded: save_fd is open on the existing directory. */
	return true;
}

/* Opens each intermediate directory under save_fd without following symlinks. */
static int
open_save_parent_fd(
	const char *const *parts,
	size_t part_count,
	int *owned_fd)
{
	size_t index;
	int current_fd;
	int next_fd;

	*owned_fd = -1;
	current_fd = save_fd;

	/* Walk each parent component strictly with O_NOFOLLOW. */
	for (index = 0U; index + 1U < part_count; index++) {
		next_fd = openat(current_fd, parts[index], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (*owned_fd >= 0)
			close(*owned_fd);
		if (next_fd < 0) {
			*owned_fd = -1;
			return -1;
		}
		*owned_fd = next_fd;
		current_fd = next_fd;
	}

	/* Succeeded: caller closes *owned_fd if non-negative. */
	return current_fd;
}

/* Opens log.txt inside the save directory using the safe write rules. */
static void
open_log_file(void)
{
	const char *parts[1];
	int fd;

	if (log_fp != NULL || !paths_decided || log_disabled || log_opening)
		return;

	if (save_dir_path == NULL) {
		log_disabled = true;
		return;
	}

	log_opening = true;
	parts[0] = "log.txt";
	fd = open_save_write_fd(parts, 1U);
	log_opening = false;
	if (fd < 0) {
		log_disabled = true;
		return;
	}

	log_fp = fdopen(fd, "w");
	if (log_fp == NULL) {
		close(fd);
		log_disabled = true;
	}
}

/* Writes one line of the log to stderr and log.txt. */
static void
log_line(
	const char *format,
	va_list arguments)
{
	char line[4096];
	int written;

	written = vsnprintf(line, sizeof(line), format, arguments);
	if (written < 0)
		return;

	fputs(line, stderr);
	fputc('\n', stderr);

	open_log_file();
	if (log_fp != NULL) {
		fputs(line, log_fp);
		fputc('\n', log_fp);
		fflush(log_fp);
	}
}
