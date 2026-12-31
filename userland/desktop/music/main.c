/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Music's window: a libkeiland application with one window that shows the
 * view, its menu, and the view's input.  The songs are ~/Music's and the file
 * named on the command line (from Files), which plays at once.  The view's
 * requests are carried out here with the player; a song chosen is queued with
 * the songs shown (order.c), and one played to its end goes on through the
 * queue, as shuffle and repeat say (both kept in music.conf).  Songs' files
 * dropped on the window are added to the collection and played, queued in the
 * order dropped.  Ctrl+Q quits.  What happens is logged on standard error as
 * "MUSIC" lines for the tests.
 *
 *   music [--width=N] [--height=N] [--timeout-s=N] [FILE]
 */

#include "play.h"

#include "userland/desktop/drop-path/drop-path.h"
#include "userland/desktop/paths.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* The fonts, the window's first size, and the longest wait for input. */
#define MU_FONT			KEILAND_DATADIR "/fonts/keiland.ttf"
#define MU_FALLBACK_FONT	KEILAND_DATADIR "/fonts/keiland-fallback.ttf"
#define MU_WIDTH		1040U
#define MU_HEIGHT		680U
#define MU_IDLE_MS		1000
#define MU_MOVING_MS		10

/*
 * How long a lost stream is tried again while the sound service
 * starts again, and how often (microseconds: it answered EAGAIN at
 * once).
 */
#define MU_REOPEN_US		10000000U
#define MU_REOPEN_EVERY_US	500000U

/* The most glass panels of a frame. */
#define MU_PANELS_MAX		4U

/* The program that shows a song's file in its folder. */
#define MU_FILES		KEILAND_BINDIR "/files"

/* The key Q, which quits with Ctrl. */
#define MU_KEY_Q		16U

/* Previous goes to the start of the song instead after this far into it (s). */
#define MU_RESTART		3.0

/* The most files a drop adds, and the longest path of one, with its NUL. */
#define MU_DROPS_MAX		256U
#define MU_DROP_PATH_MAX	4096U

/* The folder of the songs under the home, and how often it is looked at for a change (microseconds). */
#define MU_FOLDER		"Music"
#define MU_LOOK_US		5000000U

/*
 * The window's state: the application, the window and its input, the
 * frame (its pixels, size and canvas), the text and the style, the
 * view, the player, whether a frame is due, the window changed size,
 * a widget moves, the glass was decided, the last quarter of a second
 * and the last two seconds of the position told (for the frames and
 * the log), when the folder was last looked at for a change, a song
 * to play at the next round (-1 for none: the one after a song that
 * could not go on), and how many songs in a row could not go on.  A
 * song whose stream was lost and could not be opened again at once is
 * tried again: the song, where it was, whether it was paused, until
 * when and when next (reopen_until 0 for none).
 */
struct mu_window {
	struct kl_app *app;
	struct kl_window *window;
	struct kl_ui *ui;
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	uint32_t logical_width;
	uint32_t logical_height;
	unsigned scale;
	struct kl_canvas canvas;
	int canvas_made;
	struct kl_text text;
	struct kl_style style;
	struct mu_view view;
	struct mu_player player;
	struct mu_order order;
	int dirty;
	int resized;
	/* Whether the last frame was not shown for the compositor still reading every buffer (it is drawn again after the next dispatch). */
	int present_busy;
	int moving;
	int lit_changed;
	unsigned buttons_held;
	/* Whether the drag over the window is its own (it is not taken). */
	int drop_own;
	int glass_decided;
	long quarter;
	long logged;
	uint64_t looked;
	long pending;
	size_t failed;
	long reopen_song;
	double reopen_position;
	unsigned reopen_state;
	uint64_t reopen_until;
	uint64_t reopen_next;
};

/*
 * What the view shows, kept by name while the collection changes and its
 * indexes move: the files of the song playing and of the one chosen, the
 * chosen album's title and artist, and the files of the queue's songs
 * (queued_count of them, one slot a song of the collection then).
 */
struct mu_places {
	char *playing;
	char *chosen;
	char *title;
	char *artist;
	char **queued;
	size_t queued_count;
};

/* The most items one of the menus has. */
#define MU_MENU_MAX		16U

/* The window's menu. */
static const struct kl_menu_entry mu_menu[] = {
	{ 1U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "File", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 2U, 1U, KL_MENU_ITEM_NORMAL, "Quit Music", MU_ACTION_QUIT, KL_MENU_ROLE_QUIT, KL_MENU_CTRL, 'q' },
	{ 3U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Playback", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 4U, 3U, KL_MENU_ITEM_NORMAL, "Play or Pause", MU_ACTION_PLAY, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 5U, 3U, KL_MENU_ITEM_NORMAL, "Next", MU_ACTION_NEXT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 6U, 3U, KL_MENU_ITEM_NORMAL, "Previous", MU_ACTION_PREVIOUS, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 7U, 3U, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 8U, 3U, KL_MENU_ITEM_CHECKBOX, "Shuffle", MU_ACTION_SHUFFLE, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 9U, 3U, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 10U, 3U, KL_MENU_ITEM_RADIO, "Repeat Off", MU_ACTION_REPEAT_OFF, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 11U, 3U, KL_MENU_ITEM_RADIO, "Repeat All", MU_ACTION_REPEAT_ALL, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 12U, 3U, KL_MENU_ITEM_RADIO, "Repeat One", MU_ACTION_REPEAT_ONE, KL_MENU_ROLE_NONE, 0U, 0U }
};

/*
 * The context menu of a song.  Show Album comes last, so that it is left off
 * by counting one less when that album is already all that is shown.
 */
static const struct kl_menu_entry mu_song_menu[] = {
	{ 20U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Play", MU_ACTION_PLAY_CHOSEN, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 21U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 22U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Show in Files", MU_ACTION_SHOW_FILE, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 23U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Show Album", MU_ACTION_SHOW_ALBUM, KL_MENU_ROLE_NONE, 0U, 0U }
};

/* The context menu of an album (All Songs too). */
static const struct kl_menu_entry mu_album_menu[] = {
	{ 30U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Play", MU_ACTION_PLAY_CHOSEN, KL_MENU_ROLE_NONE, 0U, 0U }
};

/* The context menu of the bar of what plays: the Playback menu's items. */
static const struct kl_menu_entry mu_bar_menu[] = {
	{ 40U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Play or Pause", MU_ACTION_PLAY, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 41U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Next", MU_ACTION_NEXT, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 42U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Previous", MU_ACTION_PREVIOUS, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 43U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 44U, KL_MENU_ROOT, KL_MENU_ITEM_CHECKBOX, "Shuffle", MU_ACTION_SHUFFLE, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 45U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 46U, KL_MENU_ROOT, KL_MENU_ITEM_RADIO, "Repeat Off", MU_ACTION_REPEAT_OFF, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 47U, KL_MENU_ROOT, KL_MENU_ITEM_RADIO, "Repeat All", MU_ACTION_REPEAT_ALL, KL_MENU_ROLE_NONE, 0U, 0U },
	{ 48U, KL_MENU_ROOT, KL_MENU_ITEM_RADIO, "Repeat One", MU_ACTION_REPEAT_ONE, KL_MENU_ROLE_NONE, 0U, 0U }
};

int main(int argc, char **argv);
static int mu_parse(int argc, char **argv, unsigned *width, unsigned *height, unsigned *timeout, const char **file);
static void mu_media_log(void *context, const char *line);
static int mu_library_start(const char *file, long *song);
static void mu_file_notice(struct mu_window *music, int error, uint64_t now_us);
static int mu_loop(struct mu_window *music, unsigned timeout);
static void mu_input(struct mu_window *music, const struct kl_window_event *event);
static void mu_context_menu(struct mu_window *music, double x, double y);
static void mu_show_file(struct mu_window *music);
static void mu_drag(struct mu_window *music, const struct kl_window_event *event);
static void mu_drop(struct mu_window *music, const char *list, size_t length, uint64_t now_us);
static void mu_requests(struct mu_window *music, uint64_t now_us);
static void mu_play_song(struct mu_window *music, long song, uint64_t now_us);
static void mu_tell(struct mu_window *music, int error, uint64_t now_us);
static void mu_gone(struct mu_window *music, long song, uint64_t now_us);
static void mu_failed(struct mu_window *music, int failure, uint64_t now_us);
static void mu_advance(struct mu_window *music, long song);
static void mu_lost(struct mu_window *music, unsigned state, uint64_t now_us);
static int mu_reopen(struct mu_window *music, uint64_t now_us);
static void mu_toggle(struct mu_window *music, uint64_t now_us);
static void mu_step(struct mu_window *music, int step, int by_user, uint64_t now_us);
static void mu_queue(struct mu_window *music, long song);
static char **mu_queue_paths(const struct mu_window *music, const struct mu_song *songs, size_t count);
static void mu_queue_follow(struct mu_window *music, char **paths, size_t count);
static void mu_modes_load(struct mu_window *music);
static void mu_modes_change(struct mu_window *music, int shuffle, unsigned repeat);
static void mu_modes_show(struct mu_window *music);
static void mu_words_open(const char *language);
static void mu_language(struct mu_window *music, const char *language);
static size_t mu_menu_translate(const struct kl_menu_entry *entries, size_t count, struct kl_menu_entry *copy);
static void mu_menu_show(struct mu_window *music);
static void mu_follow(struct mu_window *music, uint64_t now_us);
static void mu_look(struct mu_window *music, uint64_t now_us);
static void mu_reload(struct mu_window *music, uint64_t now_us);
static void mu_places_keep(const struct mu_window *music, struct mu_places *places);
static int mu_places_find(struct mu_window *music, struct mu_places *places);
static char *mu_copy(const char *text);
static int mu_resize(struct mu_window *music);
static double mu_units(unsigned scale, double pixels);
static int mu_pixel(int units, unsigned scale);
static void mu_logical_size(struct mu_window *music);
static void mu_part_pixels(const struct mu_window *music, const struct kl_rect *logical, unsigned count, struct kl_rect *pixels);
static void mu_draw(struct mu_window *music, uint64_t now_us);
static void mu_pane_finish(struct mu_window *music, uint64_t now_us, int save_all);
static int mu_wait(const struct mu_window *music, uint64_t now_us);

/*
 * Runs Music.
 */
int
main(
	int argc,
	char **argv)
{
	struct kl_window_options window_options;
	struct kl_app_options app_options;
	static struct mu_window music;
	const char *file;
	unsigned timeout;
	unsigned width;
	unsigned height;
	long song;
	size_t queued;
	int file_error;
	int status;
	int error;

	/* libmedia's log lines (the reader's and the decoders') among Music's. */
	media_set_log(mu_media_log, NULL);

	/* The command line. */
	status = mu_parse(argc, argv, &width, &height, &timeout, &file);
	if (status != 0) {
		fprintf(stderr, "usage: music [--width=N] [--height=N] [--timeout-s=N] [FILE]\n");
		return 2;
	}

	/* The fonts; without them the view shows no words. */
	error = kl_text_open(&music.text, MU_FONT, MU_FALLBACK_FONT);
	if (error != 0)
		mu_log("FONT missing error=%d", error);

	/* The songs, and the file named. */
	file_error = mu_library_start(file, &song);

	/* The view's state, with any saved albums column width loaded before the first frame. */
	error = mu_view_init(&music.view);
	if (error != 0) {
		mu_log("FAILED operation=view error=%d", error);
		return 1;
	}
	pn_keep_load(&music.view.panes, "music");
	mu_modes_load(&music);

	/* Nothing waits to play; a file named that cannot be played says why. */
	music.pending = -1;
	if (file != NULL && file_error != 0)
		mu_file_notice(&music, file_error, kl_clock_us());

	/* The sound (none is no failure: the view says why nothing plays), and the decoding add-in. */
	error = mu_player_init(&music.player);
	mu_log("AUDIO error=%d", error);
	if (error != 0)
		(void)snprintf(music.view.problem, sizeof(music.view.problem), "No sound: the sound service is not running.");
	error = app_codec_load();
	if (error != 0)
		(void)snprintf(music.view.problem, sizeof(music.view.problem), "Playing needs libavcodec (the libavcodec package).");

	/* The application. */
	memset(&app_options, 0, sizeof(app_options));
	app_options.application = "music";
	music.app = kl_app_open(&app_options);
	if (music.app == NULL) {
		mu_log("FAILED operation=app error=%d", errno);
		mu_player_release(&music.player);
		mu_view_release(&music.view);
		return 1;
	}

	/* The words in the user's language, before the window names itself. */
	mu_words_open(kl_app_language(music.app));

	/* Its window. */
	memset(&window_options, 0, sizeof(window_options));
	window_options.title = kl_tr("Music");
	window_options.width = width;
	window_options.height = height;
	window_options.present = KL_PRESENT_VULKAN;
	music.window = kl_app_window_create(music.app, &window_options);
	if (music.window == NULL) {
		mu_log("FAILED operation=window error=%d", errno);
		kl_app_close(music.app);
		mu_player_release(&music.player);
		mu_view_release(&music.view);
		return 1;
	}

	/* Follow the compositor's scale. */
	error = kl_window_follow_scale(music.window);
	if (error != 0)
		mu_log("SCALE follow=refused errno=%d", error);
	music.scale = kl_window_scale(music.window);
	if (music.scale == 0U)
		music.scale = KL_SCALE_BASE;

	/*
	 * The pointer's motions merged, and each frame drawn once the
	 * compositor took the last one: the pointer crossing the view while a
	 * frame is on its way draws its latest place once, not a frame queued
	 * for every widget it crossed (the Pi 4).
	 */
	error = kl_window_set_pacing(music.window, KL_PACING_MOTION | KL_PACING_FRAME, 0U);
	mu_log("PACING motion=1 frame=1 errno=%d", error);

	/* Songs' files dropped on the window are added and played. */
	error = kl_window_accept_drops(music.window, KL_DROP_URIS);
	if (error != 0)
		mu_log("DND accept errno=%d", error);

	/* The input of its frames. */
	music.ui = kl_ui_create();
	if (music.ui == NULL) {
		mu_log("FAILED operation=ui error=%d", errno);
		kl_app_close(music.app);
		mu_player_release(&music.player);
		mu_view_release(&music.view);
		return 1;
	}
	kl_ui_set_scale(music.ui, music.scale);

	/* The menu and the style (opaque until the first frame finds whether the window can stand on glass). */
	mu_menu_show(&music);
	music.style.text = &music.text;
	music.style.theme = kl_theme_default();
	music.style.glass = 0;
	music.view.glass = 0;
	music.quarter = -1;
	music.logged = -1;
	mu_modes_show(&music);

	/* The file named plays at once, a queue of its own. */
	if (song >= 0) {
		queued = (size_t)song;
		error = mu_order_set(&music.order, &queued, 1U, queued);
		if (error != 0)
			mu_log("QUEUE error=%d", error);
		mu_play_song(&music, song, kl_clock_us());
	}

	/* The loop until the window closes, flushing any deferred pane width save on exit. */
	status = mu_loop(&music, timeout);
	mu_pane_finish(&music, kl_clock_us(), 1);

	/* Everything goes. */
	mu_player_release(&music.player);
	mu_order_release(&music.order);
	kl_ui_destroy(music.ui);
	if (music.canvas_made)
		kl_canvas_release(&music.canvas);
	free(music.pixels);
	kl_app_close(music.app);
	mu_view_release(&music.view);
	mu_library_release();
	kl_text_close(&music.text);

	/* Reports how the loop ended. */
	if (status != 0)
		return 1;

	/* Succeeded: the window closed. */
	return 0;
}

/*
 * Writes a log line for the tests on standard error.
 */
void
mu_log(
	const char *format,
	...)
{
	va_list arguments;

	/* The line. */
	va_start(arguments, format);
	fputs("MUSIC ", stderr);
	vfprintf(stderr, format, arguments);
	fputc('\n', stderr);
	va_end(arguments);
}

/*
 * Writes a log line of Video Player's sound and decoding, which Music
 * shares, as a Music line.
 */
void
vp_log(
	const char *format,
	...)
{
	va_list arguments;

	/* The line. */
	va_start(arguments, format);
	fputs("MUSIC ", stderr);
	vfprintf(stderr, format, arguments);
	fputc('\n', stderr);
	va_end(arguments);
}

/* Writes one of libmedia's log lines as a Music line. */
static void
mu_media_log(
	void *context,
	const char *line)
{
	(void)context;

	/* The line, after Music's word. */
	fprintf(stderr, "MUSIC %s\n", line);
}

/*
 * Reads the command line; nonzero when it cannot be read.
 */
static int
mu_parse(
	int argc,
	char **argv,
	unsigned *width,
	unsigned *height,
	unsigned *timeout,
	const char **file)
{
	int index;
	int same;

	/* The defaults. */
	*width = MU_WIDTH;
	*height = MU_HEIGHT;
	*timeout = 0U;
	*file = NULL;

	/* Each argument. */
	for (index = 1; index < argc; index++) {
		/* The width. */
		same = strncmp(argv[index], "--width=", 8U);
		if (same == 0) {
			*width = (unsigned)strtoul(argv[index] + 8, NULL, 10);
			continue;
		}

		/* The height. */
		same = strncmp(argv[index], "--height=", 9U);
		if (same == 0) {
			*height = (unsigned)strtoul(argv[index] + 9, NULL, 10);
			continue;
		}

		/* The timeout. */
		same = strncmp(argv[index], "--timeout-s=", 12U);
		if (same == 0) {
			*timeout = (unsigned)strtoul(argv[index] + 12, NULL, 10);
			continue;
		}

		/* An option not known, or a second file. */
		if (argv[index][0] == '-' || *file != NULL)
			return -1;

		/* The file. */
		*file = argv[index];
	}

	/* A window needs a size. */
	if (*width == 0U || *height == 0U)
		return -1;

	/* Succeeded: the command line is read. */
	return 0;
}

/*
 * Reads the songs of the home's Music folder, and adds the file named (-1
 * for none, or one that is not a song).  Returns 0, or why the file named
 * is not a song (an errno value: ENOTSUP for one without sound).
 */
static int
mu_library_start(
	const char *file,
	long *song)
{
	char folder[1024];
	const char *home;
	size_t count;
	int error;

	/* The home's Music folder. */
	*song = -1;
	home = getenv("HOME");
	if (home == NULL || home[0] == '\0')
		home = "/tmp";
	(void)snprintf(folder, sizeof(folder), "%s/%s", home, MU_FOLDER);
	error = mu_library_scan(folder);
	(void)mu_songs(&count);
	mu_log("LIBRARY songs=%lu error=%d", (unsigned long)count, error);

	/* The file named. */
	if (file == NULL)
		return 0;
	error = mu_library_add_file(file, song);
	mu_log("FILE song=%ld error=%d", *song, error);
	if (error != 0)
		*song = -1;

	/* Succeeded: the file's outcome. */
	return error;
}

/* Says why a file named on the command line (from Files) cannot be played. */
static void
mu_file_notice(
	struct mu_window *music,
	int error,
	uint64_t now_us)
{
	/* No sound in it, not a song's kind of file, gone, or not readable. */
	if (error == ENOTSUP)
		mu_view_notice(&music->view, "This file has no sound Music can play.", now_us);
	else if (error == EINVAL)
		mu_view_notice(&music->view, "This file is not a song Music can play.", now_us);
	else if (error == ENOENT)
		mu_view_notice(&music->view, "The file is gone.", now_us);
	else
		mu_view_notice(&music->view, "The file could not be read.", now_us);
}

/*
 * Runs the window until it closes, Quit or the timeout; nonzero when
 * something failed.
 */
static int
mu_loop(
	struct mu_window *music,
	unsigned timeout)
{
	struct kl_app_event event;
	uint64_t started;
	uint64_t now;
	unsigned pane_flags;
	unsigned cursor;
	int status;
	int taken;
	int wait;

	/* The first frame. */
	status = mu_resize(music);
	if (status != 0)
		return -1;
	mu_log("READY width=%u height=%u", music->width, music->height);

	/* Each round: the input, the view's requests, the player, then a frame when something changed. */
	started = kl_clock_us();
	for (;;) {
		/* Waits for the compositor, or for the time something moves. */
		now = kl_clock_us();
		wait = mu_wait(music, now);
		status = kl_app_dispatch(music->app, wait);
		if (status != 0) {
			mu_log("DONE reason=disconnected");
			return 0;
		}

		/* The window's input and the actions of its menu. */
		for (;;) {
			taken = kl_app_take(music->app, &event);
			if (!taken)
				break;

			/* The desktop's appearance changed: the theme's colours are new. */
			if (event.kind == KL_APP_THEME) {
				music->dirty = 1;
				continue;
			}

			/* The user's language changed: the words are new. */
			if (event.kind == KL_APP_LANGUAGE) {
				mu_language(music, event.language);
				continue;
			}

			/* Another window's event is not this one's. */
			if (event.kind != KL_APP_WINDOW || event.window != music->window)
				continue;

			/* An action of the menu, or input. */
			if (event.input.kind == KL_WINDOW_ACTION) {
				if (event.input.code == MU_ACTION_SHOW_FILE)
					mu_show_file(music);
				else
					mu_view_action(&music->view, event.input.code, kl_clock_us());
				music->dirty = 1;
			} else {
				mu_input(music, &event.input);
			}
		}

		/* What the view asked, and what the player did. */
		now = kl_clock_us();
		mu_requests(music, now);
		mu_follow(music, now);
		mu_look(music, now);

		/* The end: the window closed or Quit. */
		if (music->view.quit) {
			mu_log("DONE reason=close");
			return 0;
		}

		/* The timeout, when one was given. */
		if (timeout != 0U && now - started >= (uint64_t)timeout * 1000000U) {
			mu_log("DONE reason=timeout");
			return 0;
		}

		/* A new size. */
		if (music->resized) {
			music->resized = 0;
			status = mu_resize(music);
			if (status != 0)
				return -1;
		}

		/* The view's notice gone: drawn without it. */
		if (music->view.notice[0] != '\0' && now >= music->view.notice_until) {
			music->view.notice[0] = '\0';
			music->dirty = 1;
		}

		/* Advances pane timers (delayed keyboard saves and reset redraws). */
		pane_flags = pn_tick(&music->view.panes, music->ui, now);
		if ((pane_flags & PN_WHOLE) != 0U)
			music->dirty = 1;
		if ((pane_flags & PN_PART) != 0U)
			music->lit_changed = 1;

		/* The pointer's shape follows the gap under it; the same shape again sends nothing. */
		cursor = pn_cursor(&music->view.panes);
		(void)kl_window_set_cursor(music->window, cursor);

		/* A frame, followed by any completed drag report or due pane save. */
		mu_draw(music, now);
		mu_pane_finish(music, now, 0);
	}
}

/*
 * Gives one input of the window to the view's widgets, or takes it as the
 * window's: Ctrl+Q, a new size, the close.
 */
static void
mu_input(
	struct mu_window *music,
	const struct kl_window_event *event)
{
	unsigned pane_flags;
	int taken;

	/* Ctrl+Q quits. */
	if (event->kind == KL_WINDOW_KEY && event->pressed && (event->modifiers & KL_MOD_CTRL) != 0U && event->code == MU_KEY_Q) {
		music->view.quit = 1;
		return;
	}

	/* A drag of files over the window, or dropped on it. */
	if (event->kind == KL_WINDOW_DROP_ENTER || event->kind == KL_WINDOW_DROP_MOTION ||
	    event->kind == KL_WINDOW_DROP_LEAVE || event->kind == KL_WINDOW_DROP) {
		mu_drag(music, event);
		return;
	}

	/* Lets the resizable albums divider handle pointer, touch, focus and Escape first. */
	pane_flags = pn_input(&music->view.panes, music->ui, event, music->scale);
	if ((pane_flags & PN_WHOLE) != 0U)
		music->dirty = 1;
	if ((pane_flags & PN_PART) != 0U)
		music->lit_changed = 1;
	if ((pane_flags & PN_TOOK) != 0U)
		return;

	/*
	 * The right button: a context menu at its press.  Its release is the
	 * menu's and may not come, so it is neither counted among the buttons
	 * held nor given to the widgets.
	 */
	if (event->kind == KL_WINDOW_BUTTON && event->code == KL_BUTTON_RIGHT) {
		if (event->pressed && music->buttons_held == 0U)
			mu_context_menu(music, event->x, event->y);
		return;
	}

	/*
	 * A motion of the pointer draws again only when it lights another
	 * widget or moves a held one: a frame of the whole window for every
	 * motion over Music slowed the cursor everywhere on the Pi 4.
	 */
	if (event->kind == KL_WINDOW_MOTION) {
		taken = kl_ui_pointer_motion(music->ui, mu_units(music->scale, event->x), mu_units(music->scale, event->y));
		if (taken && music->buttons_held != 0U)
			music->dirty = 1;
		else if (taken)
			music->lit_changed = 1;
		return;
	}

	/* The pointer leaving darkens the lit widget: its part alone is drawn again. */
	if (event->kind == KL_WINDOW_LEAVE) {
		taken = kl_ui_pointer_leave(music->ui);
		if (taken)
			music->lit_changed = 1;
		return;
	}

	/* The buttons held: a motion while one is held draws the whole window (a slider follows it). */
	if (event->kind == KL_WINDOW_BUTTON) {
		if (event->pressed)
			music->buttons_held++;
		else if (music->buttons_held != 0U)
			music->buttons_held--;
	}

	/* The widgets' other input draws again. */
	taken = kl_ui_window_input(music->ui, event);
	if (taken) {
		music->dirty = 1;
		return;
	}

	/* The window's own. */
	if (event->kind == KL_WINDOW_RESIZE) {
		music->resized = 1;
	} else if (event->kind == KL_WINDOW_SCALE) {
		music->scale = kl_window_scale(music->window);
		if (music->scale == 0U)
			music->scale = KL_SCALE_BASE;
		kl_ui_set_scale(music->ui, music->scale);
		if (music->canvas_made) {
			kl_canvas_set_scale(&music->canvas, music->scale);
			mu_logical_size(music);
		}
		music->dirty = 1;
	} else if (event->kind == KL_WINDOW_CLOSE) {
		music->view.quit = 1;
	}
}

/*
 * Opens the context menu of what a right press at a place (pixels) is on: a
 * song, an album or the bar; nothing elsewhere, or without the System Menu.
 */
static void
mu_context_menu(
	struct mu_window *music,
	double x,
	double y)
{
	const struct kl_menu_entry *entries;
	struct kl_menu_entry copy[MU_MENU_MAX];
	const struct mu_song *songs;
	size_t count;
	size_t total;
	unsigned on;
	long album;
	int error;

	/* The view takes the press (units): it chooses the song or shows the album. */
	on = mu_view_context(&music->view, mu_units(music->scale, x), mu_units(music->scale, y), kl_clock_us());
	music->dirty = 1;

	/* The menu of what was pressed. */
	switch (on) {
	case MU_CONTEXT_SONG:
		entries = mu_song_menu;
		count = sizeof(mu_song_menu) / sizeof(mu_song_menu[0]);

		/* Show Album is left off when only that album is shown already. */
		songs = mu_songs(&total);
		album = -1;
		if (music->view.chosen >= 0 && (size_t)music->view.chosen < total)
			album = (long)songs[music->view.chosen].album;
		if (music->view.search.length == 0U && music->view.album == album)
			count--;
		break;
	case MU_CONTEXT_ALBUM:
		entries = mu_album_menu;
		count = sizeof(mu_album_menu) / sizeof(mu_album_menu[0]);
		break;
	case MU_CONTEXT_BAR:
		entries = mu_bar_menu;
		count = sizeof(mu_bar_menu) / sizeof(mu_bar_menu[0]);
		break;
	default:
		return;
	}

	/* The compositor shows it at the press, given in pixels. */
	count = mu_menu_translate(entries, count, copy);
	error = kl_window_popup_menu(music->window, copy, count, (int)x, (int)y);
	if (error != 0)
		mu_log("CONTEXT-MENU none errno=%d", error);
}

/* Shows the chosen song's file in Files, which opens its folder with it chosen. */
static void
mu_show_file(
	struct mu_window *music)
{
	struct kl_launch_options options;
	const struct mu_song *songs;
	const char *arguments[3];
	size_t count;
	long song;
	int error;

	/* The song chosen (the menu's press chose it; a collection read again since may have none). */
	songs = mu_songs(&count);
	song = music->view.chosen;
	if (song < 0 || (size_t)song >= count)
		return;

	/* Files, on its own (its window is the compositor's to place). */
	arguments[0] = MU_FILES;
	arguments[1] = songs[song].path;
	arguments[2] = NULL;
	memset(&options, 0, sizeof(options));
	options.argv = arguments;
	error = kl_launch(music->app, &options);
	mu_log("SHOW song=%ld error=%d", song, error);
	if (error != 0)
		mu_view_notice(&music->view, "Files could not be opened.", kl_clock_us());
}

/*
 * Takes drag and drop's inputs: a drag of files is taken as a copy unless it
 * is the window's own, and a drop adds the songs it names.
 */
static void
mu_drag(
	struct mu_window *music,
	const struct kl_window_event *event)
{
	char *list;
	size_t length;
	unsigned type;
	int error;

	/* Whose drag it is, told when it comes. */
	if (event->kind == KL_WINDOW_DROP_ENTER)
		music->drop_own = event->pressed;

	/* Each of the drag and drop inputs. */
	switch (event->kind) {
	case KL_WINDOW_DROP_ENTER:
	case KL_WINDOW_DROP_MOTION:
		if (music->drop_own)
			kl_window_answer_drop(music->window, 0U, 0U);
		else
			kl_window_answer_drop(music->window, KL_DND_COPY, KL_DND_COPY);
		break;
	case KL_WINDOW_DROP_LEAVE:
		music->drop_own = 0;
		break;
	case KL_WINDOW_DROP:
		/* The list of files dropped. */
		list = NULL;
		length = 0U;
		type = 0U;
		error = kl_window_receive_drop(music->window, &list, &length, &type);
		if (music->drop_own || error != 0 || type != KL_DROP_URIS) {
			mu_log("DND drop refused errno=%d type=%u", error, type);
			free(list);
			kl_window_finish_drop(music->window, 0U);
			music->drop_own = 0;
			break;
		}

		/* The source is let go before the files are read, then they are added. */
		kl_window_finish_drop(music->window, KL_DND_COPY);
		mu_drop(music, list, length, kl_clock_us());
		free(list);
		break;
	default:
		break;
	}
}

/*
 * Adds the songs a drop names to the collection and plays them: the first
 * of them, the others queued after it in the order dropped.  Folders and
 * files that cannot be added are told; with none added nothing changes.
 */
static void
mu_drop(
	struct mu_window *music,
	const char *list,
	size_t length,
	uint64_t now_us)
{
	struct mu_places places;
	struct stat status;
	char path[MU_DROP_PATH_MAX];
	char *added[MU_DROPS_MAX];
	size_t queue[MU_DROPS_MAX];
	size_t added_count;
	size_t queue_count;
	size_t cursor;
	size_t index;
	size_t other;
	unsigned files;
	unsigned folders;
	unsigned refused;
	unsigned skipped;
	long song;
	long found;
	int directory;
	int regular;
	int result;
	int failure;
	int error;
	int over;

	/* What plays, is queued and is chosen, kept by file: adding a song moves the indexes. */
	mu_places_keep(music, &places);

	/* Each file of the list, added one by one and remembered by its path. */
	cursor = 0U;
	added_count = 0U;
	files = 0U;
	folders = 0U;
	refused = 0U;
	skipped = 0U;
	failure = 0;
	over = 0;
	for (;;) {
		error = dp_next_path(list, length, &cursor, path, sizeof(path), &skipped);
		if (error != 0)
			break;

		/* No more than a drop may add. */
		if (files == MU_DROPS_MAX) {
			over = 1;
			break;
		}
		files++;

		/* A file that is there. */
		result = stat(path, &status);
		if (result != 0) {
			failure = errno;
			refused++;
			continue;
		}

		/* Not a folder. */
		directory = S_ISDIR(status.st_mode);
		if (directory) {
			folders++;
			refused++;
			continue;
		}

		/* A file to read, not a pipe or a device. */
		regular = S_ISREG(status.st_mode);
		if (!regular) {
			failure = EINVAL;
			refused++;
			continue;
		}

		/* Into the collection. */
		error = mu_library_add_file(path, &song);
		mu_log("FILE song=%ld error=%d", song, error);
		if (error != 0) {
			failure = error;
			refused++;
			continue;
		}

		/* Its path: the next one added moves its index. */
		added[added_count] = mu_copy(path);
		if (added[added_count] == NULL) {
			failure = ENOMEM;
			refused++;
			continue;
		}
		added_count++;
	}

	/* What was kept, found again in the collection as it is now (nothing left it). */
	(void)mu_places_find(music, &places);

	/* The songs added, by their indexes now, each once. */
	queue_count = 0U;
	for (index = 0U; index < added_count; index++) {
		found = mu_library_find(added[index]);
		free(added[index]);
		if (found < 0)
			continue;
		for (other = 0U; other < queue_count; other++) {
			if (queue[other] == (size_t)found)
				break;
		}

		/* Not queued already. */
		if (other == queue_count) {
			queue[queue_count] = (size_t)found;
			queue_count++;
		}
	}

	/* A frame whatever came of it. */
	music->dirty = 1;
	mu_log("DROP files=%u songs=%lu refused=%u skipped=%u", files, (unsigned long)queue_count, refused, skipped);

	/* Nothing added: why, and what plays goes on. */
	if (queue_count == 0U) {
		if (failure != 0)
			mu_file_notice(music, failure, now_us);
		else if (folders != 0U)
			mu_view_notice(&music->view, "Drop songs, not a folder.", now_us);
		else
			mu_file_notice(music, EINVAL, now_us);
		return;
	}

	/* The songs dropped are the queue, and the first of them plays. */
	music->pending = -1;
	music->failed = 0U;
	error = mu_order_set(&music->order, queue, queue_count, queue[0]);
	if (error != 0)
		mu_log("QUEUE error=%d", error);
	mu_log("QUEUE songs=%lu at=%lu", (unsigned long)music->order.count, (unsigned long)music->order.at);
	mu_play_song(music, (long)queue[0], now_us);

	/* What was left out. */
	refused += skipped;
	if (over) {
		mu_view_notice(&music->view, "Only the first 256 files were added.", now_us);
	} else if (refused == 1U) {
		mu_view_notice(&music->view, "1 file could not be added.", now_us);
	} else if (refused != 0U) {
		mu_view_notice_refused(&music->view, refused, now_us);
	}
}

/* Carries out the view's requests with the player. */
static void
mu_requests(
	struct mu_window *music,
	uint64_t now_us)
{
	struct mu_request request;
	unsigned steps;
	int step;
	int taken;

	/* Each one, in order; Next and Previous in a row are one step, their sum, so a song is opened once. */
	step = 0;
	steps = 0U;
	for (;;) {
		taken = mu_view_take_request(&music->view, &request);
		if (!taken)
			break;
		music->dirty = 1;

		/* Next or Previous: added to the step. */
		if (request.action == MU_ACTION_NEXT || request.action == MU_ACTION_PREVIOUS) {
			if (request.action == MU_ACTION_NEXT)
				step++;
			else
				step--;
			steps++;
			continue;
		}

		/* Another request: the step before it first. */
		if (steps != 0U) {
			mu_log("STEP step=%d requests=%u", step, steps);
			mu_step(music, step, 1, now_us);
			step = 0;
			steps = 0U;
		}

		/* The request. */
		switch (request.action) {
		case MU_ACTION_SONG:
			music->failed = 0U;
			mu_queue(music, request.song);
			mu_play_song(music, request.song, now_us);
			break;
		case MU_ACTION_SHUFFLE:
			mu_modes_change(music, !music->order.shuffle, music->order.repeat);
			break;
		case MU_ACTION_REPEAT:
			mu_modes_change(music, music->order.shuffle, (music->order.repeat + 1U) % 3U);
			break;
		case MU_ACTION_REPEAT_OFF:
			mu_modes_change(music, music->order.shuffle, MU_REPEAT_OFF);
			break;
		case MU_ACTION_REPEAT_ALL:
			mu_modes_change(music, music->order.shuffle, MU_REPEAT_ALL);
			break;
		case MU_ACTION_REPEAT_ONE:
			mu_modes_change(music, music->order.shuffle, MU_REPEAT_ONE);
			break;
		case MU_ACTION_PLAY:
			mu_toggle(music, now_us);
			break;
		case MU_ACTION_SEEK:
			mu_player_seek(&music->player, request.seconds);
			mu_log("SEEK song=%ld to_ms=%lld", request.song, (long long)(request.seconds * 1000.0));
			break;
		default:
			break;
		}
	}

	/* The step the round ended with. */
	if (steps != 0U) {
		mu_log("STEP step=%d requests=%u", step, steps);
		mu_step(music, step, 1, now_us);
	}
}

/* Plays a song from its start; a song that cannot be played says why. */
static void
mu_play_song(
	struct mu_window *music,
	long song,
	uint64_t now_us)
{
	const struct mu_song *songs;
	size_t count;
	int error;

	/* A song of the collection. */
	songs = mu_songs(&count);
	if (song < 0 || (size_t)song >= count)
		return;

	/* A song chosen ends the trying again of a lost one. */
	music->reopen_until = 0;

	/* Opened and playing. */
	error = mu_player_open(&music->player, songs[song].path);
	mu_log("PLAY song=%ld error=%d problem=%d", song, error, music->player.problem);
	music->view.playing = song;
	music->view.chosen = song;
	music->view.position = 0.0;
	music->view.length = (double)songs[song].duration_ms / 1000.0;
	music->logged = -1;
	if (error == 0) {
		music->view.length = music->player.duration;
		music->view.state = MU_PLAYING;
		return;
	}

	/* Not playing; a file that went makes the collection look again and goes on. */
	music->view.state = MU_STOPPED;
	if (error == ENOENT) {
		mu_gone(music, song, now_us);
		return;
	}

	/* Why. */
	mu_tell(music, error, now_us);
}

/* Says why a song cannot be played. */
static void
mu_tell(
	struct mu_window *music,
	int error,
	uint64_t now_us)
{
	/* The add-in, the sound service, or the song. */
	if (music->player.problem == MEDIA_PROBLEM_MISSING || music->player.problem == MEDIA_PROBLEM_VERSION)
		mu_view_notice(&music->view, "Playing needs libavcodec (the libavcodec package).", now_us);
	else if (error == ENODEV)
		mu_view_notice(&music->view, "There is no sound: the sound service is not running.", now_us);
	else
		mu_view_notice(&music->view, "This song cannot be played.", now_us);
}

/*
 * A song whose file went: the folder is looked through again (the song
 * leaves the list and the queue), and the queue's next song plays at the
 * next round.
 */
static void
mu_gone(
	struct mu_window *music,
	long song,
	uint64_t now_us)
{
	const struct mu_song *songs;
	size_t count;
	size_t next;
	char *gone;
	long listed;
	long found;
	int step;
	int error;

	/* Its file (the indexes change). */
	gone = NULL;
	songs = mu_songs(&count);
	if (song >= 0 && (size_t)song < count)
		gone = mu_copy(songs[song].path);

	/* Told, and the collection again. */
	mu_log("GONE song=%ld", song);
	mu_reload(music, now_us);
	mu_view_notice(&music->view, "This song's file is gone.", now_us);

	/* The queue's next: the song gone has left the queue, or is stepped past when it is still listed. */
	step = 0;
	listed = -1;
	if (gone != NULL)
		listed = mu_library_find(gone);
	if (listed >= 0)
		step = 1;
	free(gone);

	/* The song after it, at the next round. */
	found = -1;
	error = mu_order_step(&music->order, step, 1, &next);
	if (error == 0)
		found = (long)next;
	mu_advance(music, found);
}

/* A song that stopped while it played (MU_FAIL_*): told, and the next one plays at the next round. */
static void
mu_failed(
	struct mu_window *music,
	int failure,
	uint64_t now_us)
{
	size_t next;
	long found;
	int error;

	/* Why. */
	mu_log("FAILED song=%ld reason=%d", music->view.playing, failure);
	if (failure == MU_FAIL_DECODE)
		mu_view_notice(&music->view, "This song could not be decoded.", now_us);
	else
		mu_view_notice(&music->view, "This song's file could not be read.", now_us);

	/* Stopped, and the next one. */
	music->view.state = MU_STOPPED;
	found = -1;
	error = mu_order_step(&music->order, 1, 1, &next);
	if (error == 0)
		found = (long)next;
	mu_advance(music, found);
}

/*
 * Plays a song at the next round after one that could not go on, unless
 * as many songs as the collection has failed in a row (nothing then).
 */
static void
mu_advance(
	struct mu_window *music,
	long song)
{
	size_t count;

	/* None after it. */
	if (song < 0)
		return;

	/* Every song failed in a row: no more. */
	(void)mu_songs(&count);
	music->failed++;
	if (music->failed > count) {
		mu_log("STOP failed=%lu", (unsigned long)music->failed);
		return;
	}

	/* At the next round. */
	music->pending = song;
}

/*
 * The sound's stream was lost (its service went): it is opened again and the
 * song goes on from where it was, paused when it was; with no service the
 * song stops and says so.
 */
static void
mu_lost(
	struct mu_window *music,
	unsigned state,
	uint64_t now_us)
{
	size_t count;
	double position;
	long song;

	/* The song and where it was. */
	(void)mu_songs(&count);
	song = music->view.playing;
	if (song < 0 || (size_t)song >= count)
		return;
	position = mu_player_position(&music->player);
	mu_log("AUDIO lost song=%ld ms=%lld", song, (long long)(position * 1000.0));

	/* Remembered, to be tried again while the service starts again. */
	music->reopen_song = song;
	music->reopen_position = position;
	music->reopen_state = state;
	music->reopen_until = now_us + MU_REOPEN_US;
	music->reopen_next = now_us;

	/* Opened again at once when the service is there. */
	(void)mu_reopen(music, now_us);
}

/*
 * Tries to open a lost song's stream again (its song from where it was,
 * paused when it was).  While the sound service is not there yet
 * (ENODEV) it is tried again every MU_REOPEN_EVERY_US until
 * MU_REOPEN_US went; then the song stops and says why.  Returns 1 when
 * the song plays on.
 */
static int
mu_reopen(
	struct mu_window *music,
	uint64_t now_us)
{
	const struct mu_song *songs;
	size_t count;
	long song;
	int error;

	/* Nothing to try again, or not yet. */
	if (music->reopen_until == 0U || now_us < music->reopen_next)
		return 0;

	/* The song, still in the collection. */
	songs = mu_songs(&count);
	song = music->reopen_song;
	if (song < 0 || (size_t)song >= count) {
		music->reopen_until = 0;
		return 0;
	}

	/* Opened again (the stream with it). */
	error = mu_player_open(&music->player, songs[song].path);
	music->dirty = 1;

	/* The service not there yet: tried again a little later, until the time is up. */
	if (error == ENODEV && now_us < music->reopen_until) {
		music->view.state = MU_STOPPED;
		music->reopen_next = now_us + MU_REOPEN_EVERY_US;
		return 0;
	}

	/* Tried for the last time. */
	music->reopen_until = 0;
	mu_log("AUDIO reopened song=%ld error=%d", song, error);
	if (error != 0) {
		music->view.state = MU_STOPPED;
		mu_tell(music, error, now_us);
		return 0;
	}

	/* From where it was, and paused when it was. */
	if (music->reopen_position > 0.0)
		mu_player_seek(&music->player, music->reopen_position);
	if (music->reopen_state == MU_PAUSED)
		mu_player_pause(&music->player);

	/* Succeeded: the song plays on. */
	return 1;
}

/* Plays or pauses the song; a song that ended plays again from its start. */
static void
mu_toggle(
	struct mu_window *music,
	uint64_t now_us)
{
	unsigned state;
	int ended;

	/* The player's state. */
	state = mu_player_state(&music->player, &ended);
	if (state == MU_PLAYING) {
		mu_player_pause(&music->player);
		mu_log("PAUSE song=%ld", music->view.playing);
		return;
	}

	/* Paused: on from there. */
	if (state == MU_PAUSED) {
		mu_player_play(&music->player);
		mu_log("RESUME song=%ld", music->view.playing);
		return;
	}

	/* Stopped: the song shown again from its start. */
	mu_play_song(music, music->view.playing, now_us);
}

/*
 * Goes through the queue to the next song or the one before (by_user when
 * the user pressed it, 0 when a song ended); Previous goes to the start of
 * the song instead when it has played a while.  Past the last, the player
 * stops.
 */
static void
mu_step(
	struct mu_window *music,
	int step,
	int by_user,
	uint64_t now_us)
{
	double position;
	size_t song;
	int error;

	/* Nothing playing. */
	if (music->view.playing < 0)
		return;

	/* Previous after a while: the start again (the first Previous of a step). */
	position = mu_player_position(&music->player);
	if (step < 0 && position > MU_RESTART) {
		step++;
		if (step == 0) {
			mu_player_seek(&music->player, 0.0);
			mu_log("SEEK song=%ld to_ms=0", music->view.playing);
			return;
		}
	}

	/* The queue's song there. */
	error = mu_order_step(&music->order, step, by_user, &song);
	if (error == 0) {
		mu_play_song(music, (long)song, now_us);
		return;
	}

	/* Past the end (or before the start): the song ends where it is. */
	if (step > 0) {
		mu_player_close(&music->player);
		music->view.state = MU_STOPPED;
		music->view.position = 0.0;
		mu_log("STOP song=%ld", music->view.playing);
	} else {
		mu_player_seek(&music->player, 0.0);
	}
}

/* Queues a song chosen with the songs shown around it. */
static void
mu_queue(
	struct mu_window *music,
	long song)
{
	size_t *indices;
	size_t count;
	int error;

	/* A song of the collection. */
	if (song < 0)
		return;

	/* The list shown, as it is now. */
	count = mu_view_shown(&music->view, &indices);
	error = mu_order_set(&music->order, indices, count, (size_t)song);
	if (error != 0)
		mu_log("QUEUE error=%d", error);
	mu_log("QUEUE songs=%lu at=%lu", (unsigned long)music->order.count, (unsigned long)music->order.at);
}

/* The files of the queue's songs, by their indexes, to find them again after a rescan; NULL for none or no memory. */
static char **
mu_queue_paths(
	const struct mu_window *music,
	const struct mu_song *songs,
	size_t count)
{
	char **paths;
	size_t place;
	size_t song;

	/* Nothing queued. */
	if (music->order.count == 0U || count == 0U)
		return NULL;

	/* One slot for each song of the collection. */
	paths = calloc(count, sizeof(*paths));
	if (paths == NULL)
		return NULL;

	/* The queued songs' files. */
	for (place = 0U; place < music->order.count; place++) {
		song = music->order.base[place];
		if (song < count && paths[song] == NULL)
			paths[song] = mu_copy(songs[song].path);
	}

	/* Succeeded: the files are kept. */
	return paths;
}

/* Finds the queue's songs again in the collection read again (paths as mu_queue_paths gave them), and frees paths. */
static void
mu_queue_follow(
	struct mu_window *music,
	char **paths,
	size_t count)
{
	size_t *map;
	size_t index;
	long found;

	/* Without the files or the map the queue cannot be followed, and is empty. */
	map = NULL;
	if (paths != NULL)
		map = malloc(count * sizeof(*map));
	if (map == NULL)
		mu_order_release(&music->order);

	/* Each song's new index, or gone. */
	for (index = 0U; paths != NULL && index < count; index++) {
		if (map != NULL) {
			found = -1;
			if (paths[index] != NULL)
				found = mu_library_find(paths[index]);
			map[index] = MU_ORDER_GONE;
			if (found >= 0)
				map[index] = (size_t)found;
		}
		free(paths[index]);
	}

	/* The queue follows. */
	if (map != NULL)
		mu_order_renumber(&music->order, map, count);
	free(map);
	free(paths);
}

/* Reads shuffle and repeat from music.conf, and seeds the mixing from the time. */
static void
mu_modes_load(
	struct mu_window *music)
{
	struct kl_settings *settings;
	int repeat;

	/* The mixing differs from run to run. */
	music->order.seed = (uint32_t)kl_clock_us() ^ (uint32_t)time(NULL);

	/* The values kept, off without them. */
	settings = kl_settings_open(NULL, "music");
	if (settings == NULL)
		return;
	music->order.shuffle = kl_settings_get_int(settings, "music.shuffle", 0) != 0;
	repeat = kl_settings_get_int(settings, "music.repeat", (int)MU_REPEAT_OFF);
	if (repeat >= (int)MU_REPEAT_OFF && repeat <= (int)MU_REPEAT_ONE)
		music->order.repeat = (unsigned)repeat;
	kl_settings_close(settings);
}

/* Takes a new shuffle and repeat: the queue follows, they are kept in music.conf and shown. */
static void
mu_modes_change(
	struct mu_window *music,
	int shuffle,
	unsigned repeat)
{
	struct kl_settings *settings;
	int error;

	/* The queue's order and its repeating. */
	if (shuffle != music->order.shuffle)
		mu_order_shuffle(&music->order, shuffle);
	music->order.repeat = repeat;
	mu_log("MODES shuffle=%d repeat=%u", music->order.shuffle, music->order.repeat);
	mu_modes_show(music);

	/* Kept for the next run. */
	settings = kl_settings_open(NULL, "music");
	if (settings == NULL) {
		mu_log("MODES keep errno=%d", errno);
		return;
	}
	error = kl_settings_set_int(settings, "music.shuffle", music->order.shuffle, NULL);
	if (error == 0)
		error = kl_settings_set_int(settings, "music.repeat", (int)music->order.repeat, NULL);
	if (error != 0)
		mu_log("MODES keep errno=%d", error);
	kl_settings_close(settings);
}

/* Shows shuffle and repeat in the view's buttons and the menu's marks. */
static void
mu_modes_show(
	struct mu_window *music)
{
	static const uint32_t actions[3] = { MU_ACTION_REPEAT_OFF, MU_ACTION_REPEAT_ALL, MU_ACTION_REPEAT_ONE };
	unsigned state;
	unsigned mode;

	/* The buttons. */
	music->view.shuffle = music->order.shuffle;
	music->view.repeat = music->order.repeat;
	music->dirty = 1;

	/* The menu's check and its one radio. */
	state = 0U;
	if (music->order.shuffle)
		state = KL_ACTION_CHECKED;
	(void)kl_window_set_action_state(music->window, MU_ACTION_SHUFFLE, state);
	for (mode = MU_REPEAT_OFF; mode <= MU_REPEAT_ONE; mode++) {
		state = 0U;
		if (music->order.repeat == mode)
			state = KL_ACTION_CHECKED;
		(void)kl_window_set_action_state(music->window, actions[mode], state);
	}
}

/*
 * Tells the view what the player does: its state and position (a frame
 * each quarter of a second while it plays), and goes on to the next song
 * when one ended.
 */
static void
mu_follow(
	struct mu_window *music,
	uint64_t now_us)
{
	unsigned state;
	double position;
	long quarter;
	long pending;
	long two;
	int failure;
	int ended;
	int lost;

	/* A lost song's stream tried again while its service starts again. */
	(void)mu_reopen(music, now_us);

	/* A song waiting to play, after one that could not go on. */
	if (music->pending >= 0) {
		pending = music->pending;
		music->pending = -1;
		mu_play_song(music, pending, now_us);
	}

	/* The state, and the end of a song: the next one, or the end of the list. */
	state = mu_player_state(&music->player, &ended);
	if (ended) {
		mu_log("ENDED song=%ld", music->view.playing);
		music->failed = 0U;
		mu_step(music, 1, 0, now_us);
		state = mu_player_state(&music->player, &ended);
	}

	/* A song that could not go on: told, and the next one. */
	failure = mu_player_failure(&music->player);
	if (failure != 0) {
		mu_failed(music, failure, now_us);
		state = mu_player_state(&music->player, &ended);
	}

	/* The sound's service went while a song plays or is paused: the stream is opened again. */
	if (music->view.playing >= 0 && state != MU_STOPPED) {
		lost = vp_audio_lost(&music->player.audio);
		if (lost) {
			mu_lost(music, state, now_us);
			state = mu_player_state(&music->player, &ended);
		}
	}

	/* A new state, drawn and told. */
	if (state != music->view.state && music->view.playing >= 0) {
		music->view.state = state;
		music->dirty = 1;
		mu_log("STATE song=%ld state=%u", music->view.playing, state);
	}

	/* The position: a frame each quarter of a second; a song that played a second is no failure. */
	if (state == MU_STOPPED)
		return;
	position = mu_player_position(&music->player);
	music->view.position = position;
	if (position >= 1.0)
		music->failed = 0U;
	quarter = (long)(position * 4.0);
	if (quarter != music->quarter) {
		music->quarter = quarter;
		music->dirty = 1;
	}

	/* The log line each two seconds. */
	two = (long)(position / 2.0);
	if (two != music->logged) {
		music->logged = two;
		mu_log("POSITION song=%ld ms=%lld", music->view.playing, (long long)(position * 1000.0));
	}
}

/* Looks at the folder every few seconds; when it changed, the collection is made again. */
static void
mu_look(
	struct mu_window *music,
	uint64_t now_us)
{
	int changed;

	/* Not yet. */
	if (now_us - music->looked < MU_LOOK_US)
		return;
	music->looked = now_us;

	/* Changed: looked through again. */
	changed = mu_library_changed();
	if (changed)
		mu_reload(music, now_us);
}

/*
 * Looks through the folder again and keeps what plays, the song chosen and
 * the album chosen (by the songs' files and the album's name); a song
 * playing that went stops.
 */
static void
mu_reload(
	struct mu_window *music,
	uint64_t now_us)
{
	struct mu_places places;
	size_t song_count;
	size_t album_count;
	int gone;
	int error;

	/* What is shown and queued, by name. */
	mu_places_keep(music, &places);

	/* The collection again; the pictures go with the albums. */
	mu_view_forget_pictures(&music->view);
	error = mu_library_rescan();
	(void)mu_songs(&song_count);
	(void)mu_albums(&album_count);
	mu_log("RESCAN songs=%lu albums=%lu error=%d", (unsigned long)song_count, (unsigned long)album_count, error);

	/* Found again; a song playing that went is stopped. */
	gone = mu_places_find(music, &places);
	if (gone) {
		mu_player_close(&music->player);
		music->view.state = MU_STOPPED;
		music->view.position = 0.0;
		mu_log("GONE song=-1");
		mu_view_notice(&music->view, "This song's file is gone.", now_us);
	}

	/* A frame. */
	music->dirty = 1;
}

/* Keeps what is shown and queued by name, before the collection's indexes change. */
static void
mu_places_keep(
	const struct mu_window *music,
	struct mu_places *places)
{
	const struct mu_song *songs;
	const struct mu_album *albums;
	size_t song_count;
	size_t album_count;

	/* The song playing, the one chosen and the album chosen. */
	memset(places, 0, sizeof(*places));
	songs = mu_songs(&song_count);
	albums = mu_albums(&album_count);
	if (music->view.playing >= 0 && (size_t)music->view.playing < song_count)
		places->playing = mu_copy(songs[music->view.playing].path);
	if (music->view.chosen >= 0 && (size_t)music->view.chosen < song_count)
		places->chosen = mu_copy(songs[music->view.chosen].path);
	if (music->view.album >= 0 && (size_t)music->view.album < album_count) {
		places->title = mu_copy(albums[music->view.album].title);
		places->artist = mu_copy(albums[music->view.album].artist);
	}

	/* The queue's songs, by their files. */
	places->queued = mu_queue_paths(music, songs, song_count);
	places->queued_count = song_count;
}

/*
 * Finds again, in the collection as it is now, what mu_places_keep kept,
 * and frees it: the queue, the song playing and the one chosen by their
 * files, the album by its name and artist (every song when it went).
 * Returns 1 when the song that was playing went, 0 otherwise.
 */
static int
mu_places_find(
	struct mu_window *music,
	struct mu_places *places)
{
	const struct mu_album *albums;
	size_t album_count;
	size_t index;
	int gone;
	int same;

	/* The queue follows its songs. */
	mu_queue_follow(music, places->queued, places->queued_count);

	/* The songs, found again by their files. */
	music->view.playing = -1;
	music->view.chosen = -1;
	if (places->playing != NULL)
		music->view.playing = mu_library_find(places->playing);
	if (places->chosen != NULL)
		music->view.chosen = mu_library_find(places->chosen);
	gone = 0;
	if (places->playing != NULL && music->view.playing < 0)
		gone = 1;

	/* The album, found again by its name and artist. */
	albums = mu_albums(&album_count);
	music->view.album = -1;
	for (index = 0; places->title != NULL && places->artist != NULL && index < album_count; index++) {
		same = strcmp(albums[index].title, places->title) == 0 && strcmp(albums[index].artist, places->artist) == 0;
		if (same) {
			music->view.album = (long)index;
			break;
		}
	}

	/* The names go (the queue's files went with mu_queue_follow). */
	free(places->playing);
	free(places->chosen);
	free(places->title);
	free(places->artist);
	memset(places, 0, sizeof(*places));

	/* Succeeded: whether the playing song went. */
	return gone;
}

/* Copies a string (NULL without memory). */
static char *
mu_copy(
	const char *text)
{
	size_t length;
	char *copy;

	/* The bytes with the NUL. */
	length = strlen(text) + 1U;
	copy = malloc(length);
	if (copy == NULL)
		return NULL;
	memcpy(copy, text, length);

	/* Succeeded: the copy. */
	return copy;
}

/*
 * Remakes the presenter and the canvas at the window's size; nonzero when
 * it cannot.
 */
static int
mu_resize(
	struct mu_window *music)
{
	uint32_t *pixels;
	int see_through;
	int status;

	/* The presenter at the window's size. */
	status = kl_window_present_resize(music->window, &music->width, &music->height);
	if (status != 0) {
		mu_log("FAILED operation=present error=%d", status);
		return -1;
	}

	/* The compositor's glass, when the frames are blended by their alpha (decided at the first size). */
	if (!music->glass_decided) {
		music->glass_decided = 1;
		see_through = kl_window_see_through(music->window);
		if (see_through) {
			music->style.glass = 1;
			music->view.glass = 1;
		}

		/* The log line the tests read. */
		mu_log("GLASS see_through=%d", see_through);
	}

	/* A frame's pixels of its size. */
	pixels = malloc((size_t)music->width * (size_t)music->height * sizeof(pixels[0]));
	if (pixels == NULL)
		return -1;

	/* The canvas on them, in place of the old one. */
	if (music->canvas_made)
		kl_canvas_release(&music->canvas);
	music->canvas_made = 0;
	free(music->pixels);
	music->pixels = pixels;
	status = kl_canvas_init(&music->canvas, music->pixels, (size_t)music->width, (int)music->width, (int)music->height);
	if (status != 0)
		return -1;
	kl_canvas_set_scale(&music->canvas, music->scale);
	mu_logical_size(music);

	/* Succeeded: drawn again at the new size. */
	music->canvas_made = 1;
	music->style.canvas = &music->canvas;
	music->dirty = 1;
	return 0;
}

/*
 * Draws and shows a frame when something changed or moves, then gives the
 * view the keys no widget took.
 */
static void
mu_draw(
	struct mu_window *music,
	uint64_t now_us)
{
	struct kl_glass_panel panels[MU_PANELS_MAX];
	struct kl_rect parts[KL_FRAME_PARTS_MAX];
	struct kl_event event;
	uint64_t started_us;
	uint64_t ended_us;
	unsigned pane_flags;
	unsigned part_count;
	unsigned index;
	size_t count;
	int whole;
	int need;
	int pace;
	int status;
	int error;
	int taken;

	/* Nothing changed and nothing moves: no frame. */
	if (!music->dirty && !music->moving && !music->view.seek_pending && !music->lit_changed)
		return;

	/*
	 * A frame once the compositor took the last one: until then nothing
	 * is consumed, so what changes meanwhile is drawn as one frame in its
	 * latest state.
	 */
	pace = kl_window_frame_wait(music->window, now_us);
	if (pace != 0)
		return;

	/*
	 * Only another widget lit: the frame is drawn and shown within the
	 * parts the widgets tell alone: the widget lit when the last frame
	 * was drawn and the one lit now; none when the pointer came back to
	 * the widget lit then.
	 */
	part_count = 0;
	if (!music->dirty && !music->moving && !music->view.seek_pending && music->lit_changed) {
		need = kl_ui_take_frame(music->ui, parts, KL_FRAME_PARTS_MAX, &part_count);
		if (need == KL_FRAME_NONE) {
			music->lit_changed = 0;
			return;
		}
		if (need == KL_FRAME_WHOLE)
			part_count = 0;
	}
	music->lit_changed = 0;

	/* Records the frame start time and whether the whole window is being drawn. */
	started_us = kl_clock_us();
	whole = 0;
	if (part_count == 0U)
		whole = 1;

	/* The view, all of it. */
	music->dirty = 0;
	if (part_count == 0U) {
		kl_ui_begin(music->ui, now_us);
		mu_view_draw(&music->view, music->ui, &music->style, (int)music->logical_width, (int)music->logical_height, now_us);
		music->moving = kl_ui_end(music->ui, now_us);
	}

	/* Or within each part in turn, the rest keeping the last frame's pixels. */
	for (index = 0; index < part_count; index++) {
		kl_canvas_clip_push(&music->canvas, &parts[index]);
		kl_ui_begin(music->ui, now_us);
		mu_view_draw(&music->view, music->ui, &music->style, (int)music->logical_width, (int)music->logical_height, now_us);
		music->moving = kl_ui_end(music->ui, now_us);
		kl_canvas_clip_pop(&music->canvas);
	}
	kl_ui_window_text(music->ui, music->window);

	/* A click changed what was drawn before it: another frame. */
	if (music->view.again) {
		music->view.again = 0;
		music->dirty = 1;
	}

	/* The glass's panels for the frame; a compositor without glass leaves the window opaque from the next one. */
	if (music->view.glass) {
		count = mu_view_panels(&music->view, (int)music->logical_width, (int)music->logical_height, panels, MU_PANELS_MAX);
		for (index = 0U; index < (unsigned)count; index++) {
			panels[index].x = mu_pixel(panels[index].x, music->scale);
			panels[index].y = mu_pixel(panels[index].y, music->scale);
			panels[index].width = mu_pixel(panels[index].width, music->scale);
			panels[index].height = mu_pixel(panels[index].height, music->scale);
			panels[index].radius = (float)mu_pixel((int)(panels[index].radius + 0.5f), music->scale);
		}
		error = kl_window_set_glass(music->window, panels, count);
		if (error != 0) {
			mu_log("GLASS failed error=%d", error);
			music->view.glass = 0;
			music->style.glass = 0;
			music->dirty = 1;
		}
	}

	/* The frame shown, by its parts alone when it was drawn so. */
	if (part_count != 0U && music->scale != KL_SCALE_BASE) {
		struct kl_rect pixel_parts[KL_FRAME_PARTS_MAX];

		mu_part_pixels(music, parts, part_count, pixel_parts);
		status = kl_window_present_parts(music->window, music->pixels, (size_t)music->width, pixel_parts, part_count);
	} else {
		status = kl_window_present_parts(music->window, music->pixels, (size_t)music->width, parts, part_count);
	}
	if (status == EAGAIN)
		music->resized = 1;
	music->present_busy = (status == EBUSY);
	if (music->present_busy)
		music->dirty = 1;

	/* Reports the completed frame duration for live/guide drag mode selection. */
	ended_us = kl_clock_us();
	pn_drawn(&music->view.panes, started_us, ended_us, whole);

	/* The keys no widget took go to the focused pane divider first, then the view. */
	for (;;) {
		taken = kl_ui_take(music->ui, &event);
		if (!taken)
			break;
		if (event.kind == KL_EVENT_KEY) {
			pane_flags = pn_key(&music->view.panes, music->ui, &event, now_us);
			if ((pane_flags & PN_WHOLE) != 0U)
				music->dirty = 1;
			if ((pane_flags & PN_PART) != 0U)
				music->lit_changed = 1;
			if ((pane_flags & PN_TOOK) != 0U)
				continue;
			mu_view_key(&music->view, event.code, event.modifiers, now_us);
			music->dirty = 1;
		}
	}
}

/* Logs any completed pane drag report and persists due pane width changes. */
static void
mu_pane_finish(
	struct mu_window *music,
	uint64_t now_us,
	int save_all)
{
	struct pn_report report;
	int has_report;
	int error;

	/* Emits one log line when a pointer or touch drag finished. */
	has_report = pn_take_report(&music->view.panes, &report);
	if (has_report) {
		mu_log("PANE index=%u from=%d to=%d way=%s frames=%u longest_us=%llu whole_us=%llu",
		       report.index,
		       report.from,
		       report.to,
		       report.way,
		       report.frames,
		       (unsigned long long)report.longest_us,
		       (unsigned long long)report.whole_us);
	}

	/* Writes due width changes (or all pending widths at exit) and logs any write error once. */
	error = pn_keep_save(&music->view.panes, "music", now_us, save_all);
	if (error != 0)
		mu_log("PANE save error=%d", error);
}

/*
 * Reports how long the loop may wait for input (ms): no time while a frame is
 * due or a request waits, a frame's time while a widget moves, until the
 * compositor took the last frame (its answer wakes the wait), the view's own
 * time, or a second.
 */
static int
mu_wait(
	const struct mu_window *music,
	uint64_t now_us)
{
	int pace;
	int pane_wait;
	int wait;

	/* Wakes at once when a pane reset redraw or delayed settings save is due. */
	pane_wait = pn_wait(&music->view.panes, now_us);
	if (pane_wait == 0)
		return 0;

	/* A frame wanted: whether it may be drawn now, or how long the compositor's answer is waited for at most (-1: until it comes). */
	pace = -1;
	if (music->dirty || music->lit_changed || music->moving)
		pace = kl_window_frame_wait(music->window, now_us);

	/* A frame due now, or a request waiting (which does not wait for the compositor). */
	if (pace == 0 && !music->present_busy && (music->dirty || music->lit_changed))
		return 0;
	if (music->view.request_count != 0U)
		return 0;

	/* Something moving, or a frame the compositor could not take yet (it waits for a buffer it gives back, which arrives as an event). */
	if (pace == 0 && (music->moving || music->present_busy))
		return MU_MOVING_MS;

	/* The view's time, or a second. */
	wait = mu_view_wait(&music->view, now_us);
	if (wait < 0 || wait > MU_IDLE_MS)
		wait = MU_IDLE_MS;

	/* Caps the wait by the next delayed pane width save if sooner. */
	if (pane_wait > 0 && pane_wait < wait)
		wait = pane_wait;

	/* The compositor's answer, waited for at most so long. */
	if (pace > 0 && pace < wait)
		wait = pace;
	return wait;
}

/* Turns pixels from the window into logical units at the window's scale. */
static double
mu_units(
	unsigned scale,
	double pixels)
{
	/* At 100 % the pixels are the units. */
	if (scale == 0U || scale == KL_SCALE_BASE)
		return pixels;
	return pixels * (double)KL_SCALE_BASE / (double)scale;
}

/* Turns a logical length into pixels at the window's scale. */
static int
mu_pixel(
	int units,
	unsigned scale)
{
	/* At 100 % the units are the pixels. */
	if (scale == 0U || scale == KL_SCALE_BASE)
		return units;
	if (units >= 0)
		return (units * (int)scale + (int)KL_SCALE_BASE / 2) / (int)KL_SCALE_BASE;
	return -((-units * (int)scale + (int)KL_SCALE_BASE / 2) / (int)KL_SCALE_BASE);
}

/* Computes the logical size of the canvas. */
static void
mu_logical_size(
	struct mu_window *music)
{
	struct kl_rect pixels;
	struct kl_rect units;

	/* Convert pixel canvas size to logical units. */
	pixels.x = 0;
	pixels.y = 0;
	pixels.width = (int)music->width;
	pixels.height = (int)music->height;
	kl_canvas_logical(&music->canvas, &pixels, &units);
	music->logical_width = (uint32_t)units.width;
	music->logical_height = (uint32_t)units.height;
}

/* Turns logical damage rectangles into pixel rectangles. */
static void
mu_part_pixels(
	const struct mu_window *music,
	const struct kl_rect *logical,
	unsigned count,
	struct kl_rect *pixels)
{
	unsigned index;
	int left;
	int top;
	int right;
	int bottom;

	/* Each rectangle, rounded outward and clamped to the pixel canvas. */
	for (index = 0U; index < count; index++) {
		left = (logical[index].x * (int)music->scale) / (int)KL_SCALE_BASE;
		top = (logical[index].y * (int)music->scale) / (int)KL_SCALE_BASE;
		right = ((logical[index].x + logical[index].width) * (int)music->scale + (int)KL_SCALE_BASE - 1) / (int)KL_SCALE_BASE;
		bottom = ((logical[index].y + logical[index].height) * (int)music->scale + (int)KL_SCALE_BASE - 1) / (int)KL_SCALE_BASE;
		if (left < 0)
			left = 0;
		if (top < 0)
			top = 0;
		if (right > (int)music->width)
			right = (int)music->width;
		if (bottom > (int)music->height)
			bottom = (int)music->height;
		pixels[index].x = left;
		pixels[index].y = top;
		pixels[index].width = right > left ? right - left : 0;
		pixels[index].height = bottom > top ? bottom - top : 0;
	}
}

/* Loads Music's words and the shared ones for a language. */
static void
mu_words_open(
	const char *language)
{
	int error;

	/* A missing catalog leaves the English; only a failure to read one is logged. */
	error = kl_tr_open("music", language);
	if (error != 0)
		mu_log("WORDS error=%d", error);
}

/* The user's language changed: the title, the menu and the view's words. */
static void
mu_language(
	struct mu_window *music,
	const char *language)
{
	/* The new catalog, then the words the window holds. */
	mu_words_open(language);
	kl_window_set_title(music->window, kl_tr("Music"));
	mu_menu_show(music);
	music->dirty = 1;
}

/*
 * Copies a menu's items with their words in the user's language (a
 * separator has none); returns how many were copied.
 */
static size_t
mu_menu_translate(
	const struct kl_menu_entry *entries,
	size_t count,
	struct kl_menu_entry *copy)
{
	size_t index;

	/* A table longer than the copy is cut (none is). */
	if (count > MU_MENU_MAX)
		count = MU_MENU_MAX;

	/* Each item's word. */
	for (index = 0; index < count; index++) {
		copy[index] = entries[index];
		if (copy[index].label[0] != '\0')
			copy[index].label = kl_tr(copy[index].label);
	}

	/* The copy's items. */
	return count;
}

/* Sends the window's menu in the user's language, with its marks. */
static void
mu_menu_show(
	struct mu_window *music)
{
	struct kl_menu_entry copy[MU_MENU_MAX];
	size_t count;

	/* The menu. */
	count = mu_menu_translate(mu_menu, sizeof(mu_menu) / sizeof(mu_menu[0]), copy);
	(void)kl_window_set_menu(music->window, copy, count);

	/* The marks of shuffle and repeat. */
	mu_modes_show(music);
}
