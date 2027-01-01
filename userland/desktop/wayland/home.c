/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * App Home (ws035-p069, plan/ws035/app-home-design.md): the applications'
 * home screen, under the desktop.
 *
 * Home is a mode of its own (WS181), entered the way iOS goes home
 * (ws181-p008, the 2026-10-07 UAT): the desktop layer (the wallpaper and
 * the windows) shrinks back into the distance about the output's middle
 * and fades out, and Home's content (the clock and the grid of application
 * icons on the dark stage) comes forward from the distance, growing to its
 * own size; closing is the same way back (edge.c gives the depths).  The
 * launcher in the system bar (a click or a tap), the Windows key alone, a
 * swipe up from the bottom edge of the desktop and the touch pad's two
 * fingers up from its bottom edge (the 2026-10-13 user's instruction) open
 * it, the last two following the finger.  The launcher again, the Windows
 * key, a drag down on Home, the touch pad's two fingers swiped down on it
 * (ws181-p012, following them), Esc, or starting an application closes it.  A drag from the top-left corner
 * opens nothing any more (WS184 takes that swipe).
 *
 * Typing while it is open searches: the text shows at the top and only the
 * applications whose name, command or keywords contain it stay, centred.
 * The search takes an input method's text too: while Home is open the input
 * method serves it as the compositor's own field (input-method.c,
 * kwl_home_field_state and kwl_home_field_input), its composed text shown
 * after the search on its ground (compose-text.c).
 * Enter starts the selected (at first the first) one; the arrow keys and
 * Tab move the selection; Backspace and Esc clear the search.
 *
 * Without a search the icons are in pages of as many columns and rows as
 * the output has room for, up to six and four (home-grid.h): a sideways drag on Home follows the pointer and snaps to a
 * page, the wheel and PageUp/PageDown turn pages, the dots at the bottom
 * show where one is.  A started application's icon grows as Home closes,
 * and its first window grows out of the icon's place (shell.c).
 *
 * The applications come from /etc/keiland/apps.conf, one a line:
 * name|command|keywords|RRGGBB|picture; without the file, a built-in list.
 * The picture is one of the names icons.c draws a picture for ("files",
 * "notes", "terminal", ...; ws035-p123); an application with a picture
 * shows its tile in the picture's own colours with the picture cut out
 * (icons.c, ws128-p012), one without shows its name's first letter on a
 * tile in its colour.  An application whose command names
 * an absolute path that is not there is not shown, and a name shown once
 * is not shown again (a later line gives another place it may be installed).  An application is
 * started with /bin/sh -c and the compositor's socket in its environment.
 */

#include "glass.h"
#include "compose-text.h"
#include "edge.h"
#include "touchpad.h"
#include "activation.h"
#include "ime.h"
#include "game-mode.h"
#include "notify.h"
#include "language.h"
#include "home-grid.h"

#include "userland/desktop/paths.h"
#include "userland/desktop/typed-log.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * A page of icons: how long a page turn takes, and how far a press moves
 * before it is a drag.  The columns and rows a page has, and the first
 * page's clock over its fewer rows (the 2026-10-07 UAT: Home is the place
 * to rest, its weight at the bottom), are the grid's (home-grid.h).
 */
#define HOME_PAGE_MS		200U
#define HOME_PAGE_START		10

/*
 * A sideways drag (the mouse's or a finger's on the touch screen) turns the
 * page when it went the output's width over this: an eighth (ws181-p012,
 * the 2026-10-13 UAT: half the quarter it was).
 */
#define HOME_PAGE_TURN		8

/* How long a launch waits for its window, and how far towards the top left a drag closes Home. */
#define HOME_LAUNCH_WAIT_MS	5000U

/*
 * How long a launch is remembered at all: a window that comes later than
 * HOME_LAUNCH_WAIT_MS does not grow out of the icon, but is still named as
 * the launch's (KWL GLASS launch-late), so that a slow start can be told
 * from a launch that never came (ws099-p024, BUG-147).
 */
#define HOME_LAUNCH_FORGET_MS	30000U

/* The keys that turn pages and move to the next icon. */
#define HOME_KEY_TAB		15U
#define HOME_KEY_PAGE_UP	104U
#define HOME_KEY_PAGE_DOWN	109U

/* The block caret of kana input after the search text: one full-width character of its size (SIZE_SEARCH). */
#define HOME_SEARCH_EM		24

/* The applications' list, and how many it may hold. */
#define HOME_APPS_PATH		KEILAND_SYSCONFDIR "/keiland/apps.conf"
#define HOME_APPS_MAX		48U

/* The command of a login session's Power Off, whose dialog the compositor shows itself (ws099-p037). */
#define HOME_POWER		"@power"
#define HOME_LOCK		"@lock"

/*
 * How long opening and closing take, and how far a press on the launcher
 * or in the top-left corner moves before it is no click (ws181-p008: it
 * then opens nothing, the corner's drag being WS184's).
 */
#define HOME_OPEN_MS		280U

/* How far an animation shows before its first frame, and in it when Home is not drawn at its start (review-3 B1). */
#define HOME_FIRST_STEP		0.02f
#define HOME_CLOSE_MS		240U
#define HOME_DRAG_START		14
#define HOME_THRESHOLD		0.30f

/* The corner whose press is the launcher's too. */
#define HOME_CORNER		28

/*
 * Home is a mode of its own (WS181, the 2026-10-07 UAT): none of the
 * desktop stays in view once it is open.  The swipe up from the bottom
 * edge of the desktop opens Home: how far it moves before it is one, and
 * how far it goes for Home to be open.  The same distance down on Home
 * brings the desktop back (a drag that is mostly down closes Home);
 * HOME_THRESHOLD of it decides.
 */
#define HOME_RISE_START		12
#define HOME_RISE_DISTANCE	360.0f

/*
 * The touch pad's two fingers up from its bottom edge (the 2026-10-13
 * user's instruction; from the top edge down before, ws181-p008), and
 * their swipe down on Home (ws181-p012): the fingers' travel that opens or
 * closes Home all the way (micrometres; Wiseview's from the top edge is as
 * long, shell.c), and the speed at the lift that does it whatever the
 * travel (micrometres a second, shell.c's GESTURE_FLICK).
 */
#define HOME_PAD_UM		40000
#define HOME_PAD_FLICK		100000

/*
 * The grid: a cell's width, the icon's size and corner, the label's
 * baseline under the icon (under the floor and the reflection, ws099-p035b).
 */
#define HOME_CELL_WIDTH		KWL_HOME_CELL_WIDTH
#define HOME_ICON		KWL_HOME_ICON
#define HOME_ICON_RADIUS	18.0f
#define HOME_LABEL		49
#define HOME_LABEL_WIDTH	(HOME_CELL_WIDTH - 2)

/* Where an icon without a place is put: far off the output, to the left and up, where nothing draws or hits it. */
#define HOME_NO_PLACE		100000

/*
 * The stage (ws099-p035b, BUG-236, the user's choice A of the p035a
 * montage, dark in both appearances): the black glass over the blurred
 * desktop and the light in the top's middle; a row's glossy floor line
 * HOME_FLOOR_GAP under its tiles and how bright it is; each tile's
 * spotlight on the floor (brighter under the pointer); its reflection's
 * opacity at the floor and its height (of the tile's); the labels' white.
 */
#define HOME_STAGE_DARK		0.82f
#define HOME_STAGE_LIGHT	0.10f
#define HOME_FLOOR_GAP		6
#define HOME_FLOOR		0.10f
#define HOME_FLOOR_BANDS	24
#define HOME_SPOT		0.08f
#define HOME_SPOT_LIT		0.16f
#define HOME_REFLECTION		0.15f
#define HOME_REFLECTION_HEIGHT	0.35f
#define HOME_NAME_ALPHA		0.90f

/*
 * The content's own animation (ws099-p035c, BUG-225: the stage at once, the
 * icons after it): each icon rises HOME_CONTENT_RISE pixels and fades in
 * over HOME_CONTENT_MS, HOME_CONTENT_STEP_MS after the one before it.
 */
#define HOME_CONTENT_MS		180U
#define HOME_CONTENT_STEP_MS	30U
#define HOME_CONTENT_RISE	12.0f

/* How much a tile is whitened under the pointer. */
#define HOME_LIT		0.15f

/*
 * The tile's shading (ws035-p123): the tile is drawn in this many bands,
 * whitened towards its top by up to HOME_SHADE_LIGHT and darkened towards
 * its bottom by up to HOME_SHADE_DARK, so its colour runs smoothly as on
 * lit glass; its rim is white at HOME_RIM_ALPHA.
 */
#define HOME_SHADE_BANDS	24
#define HOME_SHADE_LIGHT	0.22f
#define HOME_SHADE_DARK		0.10f
#define HOME_RIM_ALPHA		0.22f

/* The evdev codes of the keys Home takes. */
#define HOME_KEY_ESC		1U
#define HOME_KEY_BACKSPACE	14U
#define HOME_KEY_ENTER		28U
#define HOME_KEY_KPENTER	96U
#define HOME_KEY_LEFT		105U
#define HOME_KEY_RIGHT		106U
#define HOME_KEY_UP		103U
#define HOME_KEY_DOWN		108U

/* How many ways the search finds an application, the best 1 (home_rank). */
#define HOME_RANKS		5U

/* How many evdev codes the character table covers (up to the space bar). */
#define HOME_KEYS		58U

/*
 * One application Home can start.
 */
struct home_app {
	/* The name under its icon, the command that starts it, and more words search finds it by. */
	char name[40];
	char command[160];
	char keywords[80];

	/* The colour of the letter's tile, and the picture (GLASS_ICON_APP_*, whose tile has colours of its own, or -1 for the name's first letter). */
	float color[4];
	int picture;
};

/*
 * An applications' list as it is read: on the file I/O thread, whose job
 * it is part of, or here without the thread.
 */
struct home_list {
	struct home_app apps[HOME_APPS_MAX];
	unsigned count;
};

/* A read of the list on the file I/O thread. */
struct home_read_job {
	struct kwl_lane_job lane;
	struct home_list list;
};

/*
 * The applications, read once when Home first opens or is read ahead.
 * home_app_count is 0 until then; the list is not read again while the
 * compositor runs.  home_apps_reading is set while the file I/O thread
 * reads it (Home shows no icons until it is taken).
 */
static struct home_app home_apps[HOME_APPS_MAX];
static unsigned home_app_count;
static unsigned home_apps_read;
static unsigned home_apps_reading;

/* The list read here when the file I/O thread does not take it (too large for the stack). */
static struct home_list home_list_here;

/*
 * Whether Home's opening was prepared ahead (home_prepare, ws099-p035c):
 * set once, after the list was read and the first frame drawn, for the
 * compositor's life.
 */
static unsigned home_prepared;

/*
 * The applications shown now (all, or those the search finds), as indexes
 * into home_apps, and where each one's icon is.  Laid out again on every
 * frame and every change of the search.
 */
static unsigned home_shown[HOME_APPS_MAX];
static unsigned home_shown_count;
static int32_t home_icon_x[HOME_APPS_MAX];
static int32_t home_icon_y[HOME_APPS_MAX];

/* How many pages the icons take (1 while searching). */
static unsigned home_pages = 1U;

/*
 * Whether the touch pad's gesture Home follows closes it (two fingers
 * swiped down on Home, DOWN2, ws181-p012) rather than opens it (two fingers
 * up from the pad's bottom edge on the desktop): set at the gesture's
 * beginning in kwl_home_pad, read by its later phases; the event loop's
 * thread only.
 */
static unsigned home_pad_closing;

/*
 * Whether Home's content is still coming in after it was asked to open
 * (its icons rising one after another, home_content), which may go on after
 * Home itself has opened.  Set by home_open when the content is animated,
 * cleared by kwl_home_tick once the last icon shown has come, Home goes to
 * close or a drag takes it.  While it is set the tick asks for every frame
 * (BUG-252); the event loop's thread only.
 */
static unsigned home_content_rising;

/*
 * Whether the icons are drawn as before any pointer (no icon lit, no hover
 * test): set by kwl_home_draw_content while it draws Home's picture
 * (ws211-p002 段 1); the event loop's thread only.
 */
static unsigned home_neutral;

/*
 * The timer of a launch's wait (server->home_launching): armed for
 * HOME_LAUNCH_FORGET_MS after the launch, when a launch whose window never
 * came is forgotten.  A launch ended meanwhile leaves it armed; it then
 * fires once and finds none.  Readied by the first launch; the event
 * loop's thread only.
 */
static struct kwl_timer home_launch_timer;

/*
 * The character each key types into the search (lower case), by evdev code; 0 for none.
 */
static const char home_characters[HOME_KEYS] = {
	0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', 0, 0, 0,
	'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', 0, 0, 0, 0,
	'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', 0, 0, 0, 0, 0,
	'z', 'x', 'c', 'v', 'b', 'n', 'm', 0, '.', '/', 0, 0, 0, ' '
};

static void home_read_apps(struct kwl_server *server);
static void home_list_read(struct home_list *list);
static void home_list_take(struct kwl_server *server, struct home_list *list);
static void home_read_run(struct kwl_lane_job *job);
static void home_read_done(void *context, struct kwl_lane_job *job);
static void home_read_drop(struct kwl_lane_job *job);
static int home_present(const char *name, const char *command);
static void home_add_app(struct home_list *list, const char *name, const char *command, const char *keywords, uint32_t rgb, const char *picture);
static void home_draw_letter(struct kwl_server *server, struct kwl_list *command, const struct home_app *app, int32_t x, int32_t y, float left, float top, float size, int over, float opacity);
static void home_stage(struct kwl_server *server, struct kwl_list *command, float x, float y, float width, float height, const float (*under)[4], unsigned under_count);
static void home_stage_shapes(struct kwl_server *server, struct kwl_list *command, float x, float y, float width, float height);
static void home_stage_picture(struct kwl_server *server, struct kwl_list *command);
static void home_tell_missing(struct kwl_server *server, const char *name);
static void home_draw_tile(struct kwl_server *server, struct kwl_list *command, float left, float top, float size, const float *color);
static void home_parse_line(struct home_list *list, char *line);
static uint32_t home_hex(const char *text);
static void home_layout(struct kwl_server *server);
static int32_t home_top(const struct kwl_server *server);
static void home_grid_of(const struct kwl_server *server, struct kwl_home_grid *grid);
static unsigned home_page_of(const struct kwl_server *server, unsigned slot);
static unsigned home_page_first(const struct kwl_server *server, unsigned page);
static void home_settled_log(struct kwl_server *server, int opened);
static void home_draw_clock(struct kwl_server *server, struct kwl_list *command, float opacity);
static void home_clock_texts(char *time_text, size_t time_size, char *date_text, size_t date_size);
static uint64_t home_hash(uint64_t hash, const void *bytes, size_t length);
static unsigned home_rank(const struct home_app *app, const char *query);
static unsigned home_contains(const char *text, const char *query);
static int home_icon_at(struct kwl_server *server, int32_t x, int32_t y);
static void home_draw_icon(struct kwl_server *server, struct kwl_list *command, unsigned slot, float opacity, float rise);
static float home_content(struct kwl_server *server, unsigned order, float progress, float *rise);
static int home_content_coming(struct kwl_server *server, uint64_t now);
static void home_prepare(struct kwl_server *server);
static void home_draw_floors(struct kwl_server *server, struct kwl_list *command, float opacity);
static void home_draw_floor(struct kwl_server *server, struct kwl_list *command, float left, float right, float y, float opacity);
static void home_draw_spotlight(struct kwl_server *server, struct kwl_list *command, float middle, float floor, float strength);
static void home_draw_search(struct kwl_server *server, struct kwl_list *command, float opacity);
static void home_open(struct kwl_server *server, float from, const char *via);
static void home_close(struct kwl_server *server, float from, const char *via);
static void home_settle(struct kwl_server *server, float from, float to);
static void home_erase(struct kwl_server *server, uint32_t characters);
static void home_erase_bytes(struct kwl_server *server, uint32_t bytes);
static int home_launch(struct kwl_server *server, unsigned app);
static void home_launched(struct kwl_server *server, pid_t pid, int error, void *context);
static struct kwl_object *home_running_window(struct kwl_server *server, unsigned app);
static int home_window_is_other(unsigned app, const char *app_id);
static void home_program(unsigned app, char *program, size_t size);
static void home_search_changed(struct kwl_server *server);
static void home_log_icons(void);
static float home_ease(float t);
static float home_page_position(struct kwl_server *server);
static void home_page_turn(struct kwl_server *server, int target, const char *via);
static void home_page_release(struct kwl_server *server, float progress);
static void home_draw_dots(struct kwl_server *server, struct kwl_list *command, float opacity);
static void home_select(struct kwl_server *server, int selected);
static void home_rise_release(struct kwl_server *server);
static void home_page_follow(struct kwl_server *server, int32_t dx, int32_t dy);
static void home_launch_fired(void *context, struct kwl_timer *timer);

/* The operations of a read of the list on the file I/O thread. */
static const struct kwl_lane_ops home_read_ops = {
	home_read_run,
	home_read_done,
	home_read_drop
};

/*
 * Returns how far Home is open now: 0 closed, 1 open, between while the
 * drag or the animation moves it.
 */
float
kwl_home_progress(
	struct kwl_server *server)
{
	uint64_t elapsed;
	uint64_t length;
	float t;

	/* The frame being recorded shows one progress all through (compose.c, review-3 B1). */
	if (server->home_progress_frozen)
		return server->home_progress_value;

	/* The drag, once it is one, is followed as it is. */
	if (server->home_dragging)
		return server->home_drag;

	/* An animation before its first frame stays a little on from where it starts (review-3 B1). */
	if (server->home_moving && server->home_start_pending)
		return server->home_from + (server->home_to - server->home_from) * HOME_FIRST_STEP;

	/* Settled: where it went. */
	if (!server->home_moving)
		return server->home;

	/* Moving: eased from where it started to where it goes, over the open or the close time. */
	length = HOME_CLOSE_MS;
	if (server->home_to > server->home_from)
		length = HOME_OPEN_MS;
	elapsed = kwl_milliseconds() - server->home_start_ms;
	t = (float)elapsed / (float)length;
	if (t > 1.0f)
		t = 1.0f;

	/* Reports the eased position. */
	return server->home_from + (server->home_to - server->home_from) * home_ease(t);
}

/*
 * Works out where the desktop layer is when Home is open by progress: gone
 * back into the distance about the output's middle and faded out on the
 * latter part of the way (ws181-p008, as iOS goes home; edge.c).
 */
void
kwl_home_layer(
	struct kwl_server *server,
	float progress,
	float *x,
	float *y,
	float *scale,
	float *opacity)
{
	struct kwl_edge_depth depth;

	/* The depth the rule gives for this far open. */
	kwl_edge_home_desktop(progress, (int32_t)server->width, (int32_t)server->height, &depth);

	/* Succeeded: the layer's place, scale and opacity. */
	*x = depth.x;
	*y = depth.y;
	*scale = depth.scale;
	*opacity = depth.opacity;
}

/*
 * Starts the swipe up from the bottom edge of the desktop that opens Home
 * (WS181): a left press there, with Home closed, is Home's until it is let
 * go.  Returns 1 when the press is taken.
 */
int
kwl_home_edge_press(
	struct kwl_server *server)
{
	unsigned edge;
	float progress;
	int off;

	/* A game's bottom edge is its window's (game-mode.c). */
	off = kwl_game_mode_edges_off(server);
	if (off)
		return 0;

	/* Only a press in the bottom edge's strip (edge.c). */
	edge = kwl_edge_classify(server->pointer_x, server->pointer_y, (int32_t)server->width, (int32_t)server->height, 0);
	if (edge != KWL_EDGE_BOTTOM_STRIP)
		return 0;

	/* Only with Home closed (on Home the same swipe does nothing). */
	progress = kwl_home_progress(server);
	if (progress > 0.0f || server->home_to > 0.0f)
		return 0;

	/* The swipe may start. */
	server->home_rise_press = 1;
	server->home_rise_dragging = 0;
	server->home_rise_start_y = server->pointer_y;

	/* Succeeded: the press is Home's. */
	return 1;
}

/*
 * Follows a touch pad gesture of Home's, its travel along its own way.
 * With Home closed it is two fingers up from the pad's bottom edge
 * (BOTTOM2, the 2026-10-13 user's instruction, as the touch screen's swipe
 * up from the bottom edge; TOP2 opened it before, ws181-p008): they open it
 * as far as they have come, and at their lift it opens past HOME_THRESHOLD
 * of HOME_PAD_UM or when flicked, and goes back closed otherwise (or when
 * the gesture is given up).  With Home open it is two fingers swiped down
 * (DOWN2, ws181-p012, the 2026-10-13 user's instruction, as the touch
 * screen's drag down on Home; BOTTOM2 closed it before, ws181-p009): they
 * close it the same way, the desktop coming back as they go, and Home
 * stays when they go back.  shell.c gives it every phase of the gesture.
 */
void
kwl_home_pad(
	struct kwl_server *server,
	uint32_t phase,
	int32_t travel_um,
	int32_t speed)
{
	float progress;
	float closed;

	/*
	 * The beginning: Home follows the fingers instead of its animation,
	 * closing when it shows (open, or on its way to open) and opening
	 * otherwise.
	 */
	if (phase == KWL_TOUCHPAD_PHASE_BEGIN) {
		progress = kwl_home_progress(server);
		home_pad_closing = 0U;
		if (progress > 0.0f || server->home_to > 0.0f)
			home_pad_closing = 1U;
		server->home_pad = 1;
		server->home_dragging = 1;
		server->home_moving = 0;
		server->home_drag = 0.0f;
		if (home_pad_closing)
			server->home_drag = 1.0f;
		printf("KWL HOME pad swipe closing=%u\n", home_pad_closing);
	}

	/* Something else ended the following already (Home dismissed): the rest of the gesture does nothing. */
	if (!server->home_dragging) {
		if (phase == KWL_TOUCHPAD_PHASE_END || phase == KWL_TOUCHPAD_PHASE_CANCEL)
			server->home_pad = 0;
		return;
	}

	/* How far the fingers have come of the way, from Home's side the gesture starts at. */
	progress = (float)travel_um / (float)HOME_PAD_UM;
	if (progress < 0.0f)
		progress = 0.0f;
	if (progress > 1.0f)
		progress = 1.0f;

	/* How far Home is open by it: the way itself opening, the rest of it closing. */
	closed = progress;
	if (home_pad_closing)
		progress = 1.0f - closed;
	server->home_drag = progress;
	server->dirty = 1;

	/* Under way: it follows. */
	if (phase == KWL_TOUCHPAD_PHASE_BEGIN || phase == KWL_TOUCHPAD_PHASE_UPDATE)
		return;

	/* The end of a closing: past the threshold or flicked down the desktop comes back; otherwise Home stays. */
	server->home_pad = 0;
	server->home_dragging = 0;
	if (home_pad_closing) {
		home_pad_closing = 0U;
		if (phase == KWL_TOUCHPAD_PHASE_END &&
		    (closed >= HOME_THRESHOLD || speed >= HOME_PAD_FLICK)) {
			home_close(server, progress, "pad");
			return;
		}

		/* Not far enough, or given up: Home stays open. */
		printf("KWL HOME pad stays from=%.2f\n", (double)progress);
		home_settle(server, progress, 1.0f);
		return;
	}

	/* The end of an opening: past the threshold or flicked up it opens from where the fingers left it. */
	if (phase == KWL_TOUCHPAD_PHASE_END &&
	    (progress >= HOME_THRESHOLD || speed >= HOME_PAD_FLICK)) {
		home_open(server, progress, "pad");
		return;
	}

	/* Not far enough, or given up: the desktop comes back. */
	printf("KWL HOME pad back from=%.2f\n", (double)progress);
	home_settle(server, progress, 0.0f);
}

/*
 * Draws App Home's background on a head (ws113-p015, the 2026-10-08 UAT):
 * the dark stage over the head's rectangle of the plane (heads.c's pass
 * gives it, server->view_*), without the icons, the clock or the search,
 * which are the anchor's.
 */
void
kwl_home_draw_head(
	struct kwl_server *server,
	struct kwl_list *command)
{
	/* The stage over the head, then the appearance's colours again. */
	home_stage(server, command, (float)server->view_x, (float)server->view_y, (float)server->view_width, (float)server->view_height, NULL, 0U);
	server->keep_colours = 0U;
}

/*
 * Draws the stage over a rectangle of the plane (ws099-p035b, its own
 * colours in both appearances).  Over the whole output, where it is the
 * same in every frame, it is drawn once into a picture (glass-map.c) and
 * shown as that opaque image, except under the holes (under, under_count:
 * where what is drawn over the stage hides it); elsewhere, and until the
 * picture is drawn, as its shapes.
 */
static void
home_stage(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height,
	const float (*under)[4],
	unsigned under_count)
{
	struct glass_shape shape;
	VkDescriptorSet set;
	int whole;
	int pictured;

	/* The whole output's plane, not a head's part of it, not moved with a layer. */
	whole = 0;
	if (x == 0.0f &&
	    y == 0.0f &&
	    width == (float)server->width &&
	    height == (float)server->height &&
	    server->view_width == 0U &&
	    !server->layer_on)
		whole = 1;

	/* The stage's picture, when it is drawn. */
	pictured = 0;
	if (whole)
		pictured = kwl_glass_picture_set(server, KWL_GLASS_PICTURE_STAGE, home_stage_picture, &set);
	if (!pictured) {
		home_stage_shapes(server, command, x, y, width, height);
		return;
	}

	/* The picture over the whole output, opaque, a pixel for a pixel; the stage's own colours stay. */
	server->keep_colours = 1U;
	glass_shape_init(&shape, 0.0f, 0.0f, width, height);
	shape.mode = MODE_IMAGE;
	shape.opaque = 1.0f;
	shape.set = set;
	glass_shape_draw_except(server, command, &shape, under, under_count);
}

/*
 * Asks for the stage's picture (glass-map.c) before App Home first opens,
 * so that a quiet moment draws it instead of the opening's first frames.
 */
void
kwl_home_stage_prewarm(
	struct kwl_server *server)
{
	VkDescriptorSet set;

	/* Asked for, or already drawn. */
	(void)kwl_glass_picture_set(server, KWL_GLASS_PICTURE_STAGE, home_stage_picture, &set);
}

/* Draws the stage over the whole output into its picture (glass-map.c). */
static void
home_stage_picture(
	struct kwl_server *server,
	struct kwl_list *command)
{
	/* The shapes, as a frame draws them. */
	home_stage_shapes(server, command, 0.0f, 0.0f, (float)server->width, (float)server->height);
}

/*
 * Draws the stage's shapes over a rectangle of the plane: the blurred
 * scene under black glass, and a soft bluish light from the top's middle,
 * as the bar's middle is lighter.
 */
static void
home_stage_shapes(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height)
{
	struct glass_shape shape;

	/* The stage keeps its own colours in both appearances (it is always dark). */
	server->keep_colours = 1U;

	/* The black glass over the blurred scene. */
	glass_shape_init(&shape, x, y, width, height);
	shape.mode = MODE_GLASS;
	shape.light = 1U;
	shape.color[3] = HOME_STAGE_DARK;
	glass_shape_draw(server, command, &shape);

	/* The light from the top's middle. */
	glass_shape_init(&shape, x + width * 0.3f, y - height * 0.3f, width * 0.4f, height * 0.6f);
	shape.quad[0] = x;
	shape.quad[1] = y;
	shape.quad[2] = width;
	shape.quad[3] = height;
	shape.mode = MODE_SHADOW;
	shape.radius = height * 0.3f;
	shape.soft = width * 0.3f;
	shape.color[0] = 0.80f;
	shape.color[1] = 0.86f;
	shape.color[2] = 1.0f;
	shape.color[3] = HOME_STAGE_LIGHT;
	glass_shape_draw(server, command, &shape);
}

/*
 * Draws Home, faded in by progress: the whitened blurred wallpaper and the
 * icons, and the search text while there is one.
 */
void
kwl_home_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	float progress)
{
	struct kwl_edge_depth depth;
	float content;
	float width;
	float rise;

	/* The applications and where they go. */
	home_read_apps(server);
	home_layout(server);

	/*
	 * The dark stage, whole from the start (only the icons fade in): the
	 * blurred desktop under black glass, in its own colours.
	 */
	width = (float)server->width;
	home_stage(server, command, 0.0f, 0.0f, width, (float)server->height, NULL, 0U);

	/* The stage's first frame since Home was asked to open (BUG-225's wait, measured). */
	if (!server->home_cover_logged && server->home_to > 0.0f) {
		server->home_cover_logged = 1U;
		printf("KWL HOME layer=cover after_ms=%llu\n", (unsigned long long)(kwl_milliseconds() - server->home_asked_ms));
	}

	/*
	 * The content comes forward from the distance as Home opens and goes
	 * back as it closes (ws181-p008, edge.c), drawn as a layer; the stage
	 * under it stays whole.
	 */
	kwl_edge_home_content(progress, (int32_t)server->width, (int32_t)server->height, &depth);
	server->layer_on = 1;
	server->layer_x = depth.x;
	server->layer_y = depth.y;
	server->layer_scale = depth.scale;
	server->layer_opacity = depth.opacity;

	/* The content: the clock, the floors, the icons, the search and the dots. */
	kwl_home_draw_content(server, command, progress, 0U);

	/* The content's first frame (its first icon begun). */
	content = home_content(server, 0U, progress, &rise);
	if (!server->home_content_logged && server->home_to > 0.0f && content > 0.0f) {
		server->home_content_logged = 1U;
		printf("KWL HOME layer=content after_ms=%llu\n", (unsigned long long)(kwl_milliseconds() - server->home_asked_ms));
	}

	/* The rest of the frame is drawn where it is, in the appearance's colours again. */
	server->layer_on = 0;
	server->keep_colours = 0U;
}

/*
 * Draws App Home for the plain look: one frame with nothing that moves and
 * nothing that costs more than a flat quad.  The ground is an opaque dark
 * colour in the same dark as the glass look's stage, in its own colours
 * whatever the appearance; the icons, the clock, the search and the dots
 * are the content's, drawn without the stage, the layer, the floors, the
 * spotlights and the reflections.  The plain look's bar draws over the band
 * at the top afterwards.
 */
void
kwl_home_draw_plain(
	struct kwl_server *server,
	struct kwl_list *command)
{
	static const float ground[4] = { 0.063f, 0.071f, 0.098f, 1.0f };

	/* The applications and where they go. */
	home_read_apps(server);
	home_layout(server);

	/* Home keeps its own colours, and nothing of the desktop's layer is in the way. */
	server->keep_colours = 1U;
	server->layer_on = 0;

	/* The ground over the whole output (the bar draws over its band). */
	glass_draw_solid(server, command, 0.0f, 0.0f, (float)server->width, (float)server->height, 0.0f, ground);

	/* The ground's first frame since Home was asked to open. */
	if (!server->home_cover_logged && server->home_to > 0.0f) {
		server->home_cover_logged = 1U;
		printf("KWL HOME layer=cover after_ms=%llu\n", (unsigned long long)(kwl_milliseconds() - server->home_asked_ms));
	}

	/* The content, whole at once. */
	kwl_home_draw_content(server, command, 1.0f, 0U);

	/* The content's first frame. */
	if (!server->home_content_logged && server->home_to > 0.0f) {
		server->home_content_logged = 1U;
		printf("KWL HOME layer=content after_ms=%llu\n", (unsigned long long)(kwl_milliseconds() - server->home_asked_ms));
	}

	/* The rest of the frame is drawn in the appearance's colours again. */
	server->keep_colours = 0U;
}

/*
 * Gives the tile of the application a launch from Home started, while Home
 * closes after it (the pictures' frames grow it as kwl_home_draw does,
 * layer-cache.c): its square's place and size on the output, unplaced, and
 * its corner's radius.  Returns 0 when there is none.
 */
int
kwl_home_launch_tile(
	struct kwl_server *server,
	float *x,
	float *y,
	float *size,
	float *radius)
{
	unsigned slot;

	/* Only while Home closes after a launch. */
	if (server->home_launch_app < 0 || server->home_to > 0.0f)
		return 0;

	/* The started application's icon among those shown. */
	for (slot = 0U; slot < home_shown_count; slot++) {
		if ((int)home_shown[slot] != server->home_launch_app)
			continue;
		*x = (float)home_icon_x[slot];
		*y = (float)home_icon_y[slot];
		*size = (float)HOME_ICON;
		*radius = HOME_ICON_RADIUS;
		return 1;
	}

	/* Not shown. */
	return 0;
}

/*
 * Marks the first page's clock (the time and the date under it) as damage
 * for a new minute (shell.c, ws211): the band across the output between
 * the top and the first page's icons, which holds both texts whatever
 * their width and the page shown.
 */
void
kwl_home_clock_damage(
	struct kwl_server *server)
{
	struct kwl_home_grid grid;
	int32_t grid_top;

	/* The space above the first page's icons, where home_draw_clock centres the clock. */
	home_grid_of(server, &grid);
	grid_top = grid.grid_top;
	if (grid_top < 0)
		grid_top = 0;
	kwl_damage_rect(server, 0, 0, (int32_t)server->width, grid_top);
}

/*
 * Draws App Home's stage over the whole output in its own colours (the
 * pictures' frames, layer-cache.c): the caller gives the appearance's
 * colours back (keep_colours).
 */
void
kwl_home_draw_stage(
	struct kwl_server *server,
	struct kwl_list *command,
	const float (*under)[4],
	unsigned under_count)
{
	/* The dark stage, whole, except where the layer over it hides it. */
	home_stage(server, command, 0.0f, 0.0f, (float)server->width, (float)server->height, under, under_count);
}

/*
 * Draws Home's content without the stage and without placing it (ws211-p002
 * 段 1): the first page's clock, the rows' floors, the icons shown, the
 * search text and the pages' dots, faded in by progress, where the caller's
 * layer puts them (kwl_home_draw), or as they are into Home's picture
 * (layer-cache.c).  neutral draws no icon lit under the pointer and records
 * no hover test, as the picture shows Home before any pointer.  The caller
 * keeps Home's own colours (keep_colours).
 */
void
kwl_home_draw_content(
	struct kwl_server *server,
	struct kwl_list *command,
	float progress,
	unsigned neutral)
{
	float content;
	float rise;
	unsigned order;
	unsigned slot;
	int selected;

	/* The applications and where they go. */
	home_read_apps(server);
	home_layout(server);
	home_neutral = neutral;

	/*
	 * The rows' floors, under the icons, coming in with the first of them;
	 * the first page's clock over them, except in the picture (drawn over
	 * it each frame, kwl_home_draw_clock_over).  The picture shows Home as
	 * it opens: the page's first application selected, no search
	 * (review-3 B3).
	 */
	selected = server->home_selected;
	if (neutral)
		server->home_selected = (int)home_page_first(server, server->home_page);
	content = home_content(server, 0U, progress, &rise);
	if (!neutral)
		home_draw_clock(server, command, content);
	home_draw_floors(server, command, content);

	/* Each icon shown on the output, coming in after the one before it (fading out with Home as it closes). */
	order = 0U;
	for (slot = 0U; slot < home_shown_count; slot++) {
		if (home_icon_x[slot] + HOME_CELL_WIDTH < 0 || home_icon_x[slot] - HOME_CELL_WIDTH > (int32_t)server->width)
			continue;
		content = home_content(server, order, progress, &rise);
		home_draw_icon(server, command, slot, content, rise);
		order++;
	}

	/* The search text, while something has been typed or is being composed; the pages' dots, when there are pages. */
	if (server->home_query_length != 0U || server->home_preedit[0] != '\0')
		home_draw_search(server, command, progress);
	if (home_pages > 1U)
		home_draw_dots(server, command, progress);

	/* Later drawing lights icons under the pointer again, with the selection as it is. */
	server->home_selected = selected;
	home_neutral = 0U;
}

/*
 * Draws the first page's clock over Home's picture (layer-cache.c): placed
 * as the content is for how far Home is open, faded in by it, in Home's
 * own colours.
 */
void
kwl_home_draw_clock_over(
	struct kwl_server *server,
	struct kwl_list *command,
	float progress)
{
	struct kwl_edge_depth depth;
	float saved[4];
	unsigned layer;
	unsigned keep;

	/* The content's place for this far open; the layer's as it was is given back after. */
	kwl_edge_home_content(progress, (int32_t)server->width, (int32_t)server->height, &depth);
	layer = server->layer_on;
	keep = server->keep_colours;
	saved[0] = server->layer_x;
	saved[1] = server->layer_y;
	saved[2] = server->layer_scale;
	saved[3] = server->layer_opacity;
	server->layer_on = 1U;
	server->layer_x = depth.x;
	server->layer_y = depth.y;
	server->layer_scale = depth.scale;
	server->layer_opacity = depth.opacity;
	server->keep_colours = 1U;

	/* The clock, faded in with Home. */
	home_draw_clock(server, command, progress);

	/* The drawing's state as it was. */
	server->layer_on = layer;
	server->keep_colours = keep;
	server->layer_x = saved[0];
	server->layer_y = saved[1];
	server->layer_scale = saved[2];
	server->layer_opacity = saved[3];
}

/*
 * Handles a pointer button for Home.  While Home is open (or opening) it
 * takes every button: the launcher closes it, an icon starts its
 * application, a drag turns the pages or (down) closes Home.  While it is
 * closed, a click on the launcher or in the top-left corner opens it (a
 * press there that moves away does nothing, ws181-p008), and the release of
 * the swipe up from the bottom edge (kwl_home_edge_press) opens it or not.
 * Returns 1 when the button is Home's.
 */
int
kwl_home_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	float progress;
	int app;
	int32_t x;
	int32_t y;

	/* Only the left button acts. */
	x = server->pointer_x;
	y = server->pointer_y;
	progress = kwl_home_progress(server);

	/* The end of a press on the launcher or the corner. */
	if (state == 0 && server->home_press) {
		server->home_press = 0;

		/* One that moved away was no click, and does nothing (ws181-p008). */
		if (server->home_press_moved) {
			server->home_press_moved = 0;
			return 1;
		}

		/* A click toggles Home. */
		if (progress > 0.0f && server->home_to > 0.0f) {
			home_close(server, progress, "launcher");
		} else {
			home_open(server, progress, "launcher");
		}

		/* The click was Home's. */
		return 1;
	}

	/* The end of a swipe up from the bottom edge of the desktop: far enough up opens Home, otherwise the desktop comes back. */
	if (state == 0 && server->home_rise_press) {
		home_rise_release(server);
		return 1;
	}

	/* The end of a press on Home: a page drag snaps, a drag down closes, a click on an icon starts it. */
	if (state == 0 && server->home_page_press) {
		home_page_release(server, progress);
		return 1;
	}

	/* A release Home did not start belongs to Home only while Home shows. */
	if (state == 0)
		return progress > 0.0f;

	/* The other buttons do nothing while Home shows, and are the desktop's otherwise. */
	if (button != KWL_BUTTON_LEFT)
		return progress > 0.0f;

	/* A press on the launcher or in the top-left corner: a click, unless it moves away. */
	if ((x < KWL_EDGE_LAUNCHER_WIDTH && y < KWL_GLASS_BAR) || (x < HOME_CORNER && y < HOME_CORNER)) {
		server->home_press = 1;
		server->home_press_moved = 0;
		server->home_start_x = x;
		server->home_start_y = y;
		return 1;
	}

	/* With Home closed, the press is the desktop's. */
	if (progress <= 0.0f && server->home_to <= 0.0f)
		return 0;

	/* A press on Home may be a click on an icon, a page drag, or a drag down that closes Home: its motion and release decide. */
	app = home_icon_at(server, x, y);
	server->home_page_press = 1;
	server->home_page_dragging = 0;
	server->home_page_closing = 0;
	server->home_page_start_x = x;
	server->home_page_start_y = y;
	server->home_page_app = app;
	server->home_page_offset = 0;
	return 1;
}

/*
 * Tells whether Home is open and nothing in it moves (no opening or
 * closing, drag, page turn, icons coming in or press), so that the
 * pointer's motion changes only its icons' light (damage.c).
 */
int
kwl_home_settled(
	struct kwl_server *server)
{
	/* Open, where it went. */
	if (server->home_dragging || server->home_moving || server->home < 1.0f)
		return 0;

	/* Nothing in it moves or is held. */
	if (server->home_page_moving || home_content_rising)
		return 0;
	if (server->home_page_press || server->home_rise_press || server->home_press)
		return 0;

	/* Settled. */
	return 1;
}

/*
 * Follows Home's presses: the swipe up from the bottom edge, a drag on
 * Home, and a press on the launcher that may move away.  Returns 1 when
 * the motion is Home's.
 */
int
kwl_home_motion(
	struct kwl_server *server)
{
	int32_t dx;
	int32_t dy;
	int32_t up;
	float moved;
	float progress;
	int lit;

	/* A swipe up from the bottom edge of the desktop: past HOME_RISE_START the desktop goes back with it, Home opening. */
	if (server->home_rise_press) {
		up = server->home_rise_start_y - server->pointer_y;
		if (!server->home_rise_dragging) {
			if (up < HOME_RISE_START)
				return 1;

			/* Far enough up: the swipe is one, and Home follows it instead of its animation. */
			server->home_rise_dragging = 1;
			server->home_dragging = 1;
			server->home_moving = 0;
			printf("KWL HOME rise swipe\n");
		}

		/* Home is open as far as the pointer has come up. */
		moved = (float)up / HOME_RISE_DISTANCE;
		if (moved < 0.0f)
			moved = 0.0f;
		if (moved > 1.0f)
			moved = 1.0f;

		/* The swipe has the motion. */
		server->home_drag = moved;
		server->dirty = 1;
		return 1;
	}

	/* A press on Home: past HOME_PAGE_START it is a drag, sideways turning the pages, down closing Home. */
	if (server->home_page_press) {
		dx = server->pointer_x - server->home_page_start_x;
		dy = server->pointer_y - server->home_page_start_y;
		if (!server->home_page_dragging && dx * dx + dy * dy >= HOME_PAGE_START * HOME_PAGE_START) {
			server->home_page_dragging = 1;
			home_page_follow(server, dx, dy);
		}

		/*
		 * The pages follow the pointer, only when there are pages and no
		 * search, and not past the first or the last: no page that is not
		 * there slides in (ws181-p009, the 2026-10-07 UAT).
		 */
		if (server->home_page_dragging &&
		    !server->home_page_closing &&
		    home_pages > 1U &&
		    server->home_query_length == 0U) {
			server->home_page_moving = 0;
			if (server->home_page == 0U && dx > 0)
				dx = 0;
			if (server->home_page + 1U >= home_pages && dx < 0)
				dx = 0;
			server->home_page_offset = dx;
		}

		/* A drag down brings the desktop back over Home as far as it has gone. */
		if (server->home_page_closing) {
			moved = 1.0f - (float)dy / HOME_RISE_DISTANCE;
			if (moved < 0.0f)
				moved = 0.0f;
			if (moved > 1.0f)
				moved = 1.0f;
			server->home_drag = moved;
		}

		/* Drawn again. */
		server->dirty = 1;
		return 1;
	}

	/*
	 * Without a press Home may start from, the motion is Home's only while
	 * it shows (for the hover): only an icon whose light changed is drawn
	 * again (its hover probe, home_draw_icon), else the whole output.
	 */
	if (!server->home_press) {
		progress = kwl_home_progress(server);
		if (progress > 0.0f) {
			lit = kwl_hover_damage(server);
			if (!lit)
				server->dirty = 1;
			return 1;
		}

		/* With Home closed the motion is the desktop's. */
		return 0;
	}

	/*
	 * A press on the launcher or the corner that has moved HOME_DRAG_START
	 * away is no click: its release does nothing.  The corner's drag opens
	 * nothing (ws181-p008, WS184 takes it).
	 */
	dx = server->pointer_x - server->home_start_x;
	dy = server->pointer_y - server->home_start_y;
	if (!server->home_press_moved && dx * dx + dy * dy >= HOME_DRAG_START * HOME_DRAG_START) {
		server->home_press_moved = 1;
		printf("KWL HOME press slipped\n");
	}

	/* Succeeded: the press's motion is Home's until its release. */
	return 1;
}

/*
 * Handles a key while Home shows: typing searches, Enter starts the
 * selected application, the arrows move the selection, Backspace erases,
 * Esc clears the search or closes Home.  Returns 1 when the key is Home's
 * (every key while Home shows), 0 otherwise.
 */
int
kwl_home_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	float progress;
	char character;
	int closed;

	/* Home takes the keys only while it shows or is opening. */
	progress = kwl_home_progress(server);
	if (progress <= 0.0f && server->home_to <= 0.0f)
		return 0;

	/* Releases do nothing, but are Home's too. */
	if (state == 0U)
		return 1;

	/* Routes the key by its code. */
	switch (key) {
	case HOME_KEY_ESC:
		/* Esc clears the search first, and closes Home when there is none. */
		if (server->home_query_length != 0U) {
			server->home_query_length = 0U;
			server->home_query[0] = '\0';
			home_search_changed(server);
		} else {
			home_close(server, progress, "escape");
		}

		/* The key was Home's. */
		return 1;
	case HOME_KEY_BACKSPACE:
		/* Backspace erases the last character, all its bytes. */
		if (server->home_query_length != 0U) {
			home_erase(server, 1U);
			home_search_changed(server);
		}

		/* The key was Home's. */
		return 1;
	case HOME_KEY_ENTER:
	case HOME_KEY_KPENTER:
		/* Enter starts the selected application and closes Home. */
		home_layout(server);
		if (server->home_selected >= 0 && (unsigned)server->home_selected < home_shown_count) {
			closed = home_launch(server, home_shown[server->home_selected]);
			if (!closed)
				home_close(server, progress, "launch");
		}

		/* The key was Home's. */
		return 1;
	case HOME_KEY_RIGHT:
	case HOME_KEY_DOWN:
		/* The selection moves to the next application (the page follows it). */
		home_select(server, server->home_selected + 1);
		return 1;
	case HOME_KEY_LEFT:
	case HOME_KEY_UP:
		/* And to the one before. */
		home_select(server, server->home_selected - 1);
		return 1;
	case HOME_KEY_TAB:
		/* Tab moves to the next, from the last back to the first. */
		home_layout(server);
		if (server->home_selected + 1 >= (int)home_shown_count) {
			home_select(server, 0);
		} else {
			home_select(server, server->home_selected + 1);
		}

		/* The key was Home's. */
		return 1;
	case HOME_KEY_PAGE_UP:
		/* The page before. */
		home_page_turn(server, (int)server->home_page - 1, "key");
		return 1;
	case HOME_KEY_PAGE_DOWN:
		/* The page after. */
		home_page_turn(server, (int)server->home_page + 1, "key");
		return 1;
	default:
		break;
	}

	/* Any other key that types a character adds it to the search. */
	if (key >= HOME_KEYS)
		return 1;
	character = home_characters[key];
	if (character == 0)
		return 1;

	/* The search holds what fits. */
	if (server->home_query_length + 1U >= sizeof(server->home_query))
		return 1;

	/* Succeeded: the search changes. */
	server->home_query[server->home_query_length] = character;
	server->home_query_length++;
	server->home_query[server->home_query_length] = '\0';
	home_search_changed(server);
	return 1;
}

/*
 * Reports the search as the input method's text field while Home is open
 * or opening (ws090-p022): its text, the caret at its end, and the
 * rectangle after it on the screen (the compositor's own field has no window, so
 * the rectangle is the output's).  Returns 1 with the state, 0 while Home
 * is not to be open.
 */
int
kwl_home_field_state(
	struct kwl_server *server,
	char *text,
	size_t size,
	int32_t *cursor,
	int32_t *anchor,
	int32_t *rectangle)
{
	int32_t width;
	int32_t x;

	/* Only while Home is open or opening. */
	if (server->home_to <= 0.0f || size == 0U)
		return 0;

	/* The search, the caret at its end. */
	(void)snprintf(text, size, "%s", server->home_query);
	*cursor = (int32_t)strlen(text);
	*anchor = *cursor;

	/* The caret's place after the search text, as home_draw_search centres it. */
	width = glass_text_width(server, SIZE_SEARCH, server->home_query);
	x = ((int32_t)server->width - width) / 2;
	rectangle[0] = x + width;
	rectangle[1] = KWL_GLASS_BAR + 44;
	rectangle[2] = 2;
	rectangle[3] = 40;

	/* Succeeded: the state. */
	return 1;
}

/*
 * Takes what the input method made for the search: bytes to delete before
 * the caret (its end), the text it committed (without control characters, as
 * much as fits), and the text being composed, shown after the search, with
 * its cursor or segment (artwork/compose.h).
 */
void
kwl_home_field_input(
	struct kwl_server *server,
	const char *preedit,
	int32_t begin,
	int32_t end,
	const char *commit,
	uint32_t before)
{
	size_t length;
	size_t at;
	unsigned char byte;
	int changed;

	/* The bytes before the caret, whole characters. */
	changed = 0;
	if (before != 0U && server->home_query_length != 0U) {
		home_erase_bytes(server, before);
		changed = 1;
	}

	/* The text committed, as much as fits, cut at a character's start. */
	if (commit != NULL && commit[0] != '\0') {
		length = server->home_query_length;
		for (at = 0; commit[at] != '\0' && length + 1U < sizeof(server->home_query); at++) {
			byte = (unsigned char)commit[at];
			if (byte < 0x20U || byte == 0x7fU)
				continue;
			server->home_query[length] = (char)byte;
			length++;
		}

		/* A character the room cut goes whole (a continuation byte left out means its first bytes go too). */
		while (((unsigned char)commit[at] & 0xc0U) == 0x80U && length > server->home_query_length) {
			at--;
			length--;
		}
		server->home_query[length] = '\0';
		server->home_query_length = (unsigned)length;
		changed = 1;
	}

	/* The text being composed (none: empty). */
	server->home_preedit[0] = '\0';
	if (preedit != NULL)
		(void)snprintf(server->home_preedit, sizeof(server->home_preedit), "%s", preedit);

	/* Its cursor or segment, fitted to what was kept (a character the room cut short goes). */
	length = ka_compose_trim(server->home_preedit);
	ka_compose_range_of(server->home_preedit, length, begin, end, &server->home_preedit_range);

	/* The search is drawn again with it. */
	server->dirty = 1;

	/* A changed search finds again. */
	if (changed)
		home_search_changed(server);
}

/* Erases the search's last characters, all their bytes. */
static void
home_erase(
	struct kwl_server *server,
	uint32_t characters)
{
	uint32_t erased;

	/* Each character: back over its continuation bytes to its first. */
	for (erased = 0U; erased < characters && server->home_query_length != 0U; erased++) {
		server->home_query_length--;
		while (server->home_query_length != 0U && ((unsigned char)server->home_query[server->home_query_length] & 0xc0U) == 0x80U)
			server->home_query_length--;
	}

	/* The new end. */
	server->home_query[server->home_query_length] = '\0';
}

/* Erases at least a number of bytes from the search's end, back to a character's start. */
static void
home_erase_bytes(
	struct kwl_server *server,
	uint32_t bytes)
{
	/* The bytes, or all of them. */
	if (bytes >= server->home_query_length)
		server->home_query_length = 0U;
	else
		server->home_query_length -= bytes;

	/* Back to a character's start. */
	while (server->home_query_length != 0U && ((unsigned char)server->home_query[server->home_query_length] & 0xc0U) == 0x80U)
		server->home_query_length--;
	server->home_query[server->home_query_length] = '\0';
}

/*
 * Keeps Home's animation drawing until it settles: each of its frames
 * asks for the next while it moves, so it steps with the frames'
 * completions.  (The applications Home started are collected by the
 * event loop after their SIGCHLD, main.c.)
 */
void
kwl_home_tick(
	struct kwl_server *server)
{
	uint64_t elapsed;
	uint64_t length;
	uint64_t now;
	int coming;

	/*
	 * The applications' list is read ahead once the output shows
	 * (ws099-p002, C5): Home's first opening does not wait for the file
	 * and for each program to be looked up.
	 */
	if (server->windowed) {
		home_read_apps(server);
		home_prepare(server);
	}

	/* A page turn draws every frame until it is done; then where the icons are is logged. */
	now = kwl_milliseconds();
	if (server->home_page_moving) {
		server->dirty = 1;
		if (now - server->home_page_start_ms >= HOME_PAGE_MS) {
			server->home_page_moving = 0;
			home_layout(server);
			printf("KWL HOME page settled page=%u pages=%u\n", server->home_page + 1U, home_pages);
			home_log_icons();
		}
	}

	/*
	 * The icons coming in one after another draw every frame until the last
	 * one shown has come, also after Home itself has opened.  The tick asks
	 * for the frames: one asked for while a frame is drawn is dropped when
	 * it is submitted (compose.c), and only input asked for the next one
	 * (BUG-252, the 5330's i915).  The frame after the end shows them all.
	 */
	if (home_content_rising) {
		server->dirty = 1;
		coming = home_content_coming(server, now);
		if (!coming)
			home_content_rising = 0U;
	}

	/* No animation: nothing to draw. */
	if (!server->home_moving)
		return;

	/* The animation draws every frame; at its end Home is where it went. */
	server->dirty = 1;
	length = HOME_CLOSE_MS;
	if (server->home_to > server->home_from)
		length = HOME_OPEN_MS;
	if (server->home_start_pending)
		return;
	elapsed = kwl_milliseconds() - server->home_start_ms;
	if (elapsed < length)
		return;

	/* Settled: opened or closed. */
	server->home_moving = 0;
	server->home = server->home_to;
	home_settled_log(server, server->home > 0.0f);
}

/*
 * Turns Home's pages with the wheel (either direction, a page a notch)
 * while Home shows.  Returns 1 when the scrolling is Home's.
 */
int
kwl_home_axis(
	struct kwl_server *server,
	int32_t vertical,
	int32_t horizontal)
{
	float progress;
	int32_t steps;

	/* Home takes the wheel only while it shows. */
	progress = kwl_home_progress(server);
	if (progress <= 0.0f && server->home_to <= 0.0f)
		return 0;

	/* Down or right is the next page, up or left the one before. */
	steps = vertical + horizontal;
	if (steps > 0)
		home_page_turn(server, (int)server->home_page + 1, "wheel");
	if (steps < 0)
		home_page_turn(server, (int)server->home_page - 1, "wheel");
	return 1;
}

/*
 * Tells a newly mapped window whether it is the one a launch from Home
 * waits for: once, with the icon's rectangle (x, y, width, height) it grows
 * from.  Returns 1 when it is and came within HOME_LAUNCH_WAIT_MS (it grows
 * out of the icon), 2 when it came later (it is the launch's but does not
 * grow), and 0 when no launch waits.
 */
int
kwl_home_launched(
	struct kwl_server *server,
	int32_t *rect)
{
	uint64_t waited;

	/* No launch waits (or it was forgotten, HOME_LAUNCH_FORGET_MS). */
	if (!server->home_launching)
		return 0;
	server->home_launching = 0;
	waited = kwl_milliseconds() - server->home_launch_ms;

	/* A window that came too late to grow out of the icon is still the launch's. */
	if (waited > HOME_LAUNCH_WAIT_MS) {
		printf("KWL HOME launched-late waited_ms=%llu at_ms=%llu\n", (unsigned long long)waited, (unsigned long long)kwl_milliseconds());
		memcpy(rect, server->home_launch_rect, sizeof(server->home_launch_rect));
		return 2;
	}

	/* The time from the icon's click to the window's first image (ws099-p016 measures it). */
	printf("KWL HOME launched waited_ms=%llu at_ms=%llu\n", (unsigned long long)waited, (unsigned long long)kwl_milliseconds());

	/* Succeeded: the icon's place. */
	memcpy(rect, server->home_launch_rect, sizeof(server->home_launch_rect));
	return 1;
}

/*
 * Opens App Home, or closes it when it shows or is opening (the Windows
 * key pressed alone, ws142-p002, seat.c).
 */
void
kwl_home_toggle(
	struct kwl_server *server,
	const char *via)
{
	float progress;

	/* Showing or opening: it closes, the way its launcher closes it. */
	progress = kwl_home_progress(server);
	if (progress > 0.0f && server->home_to > 0.0f) {
		kwl_home_dismiss(server, via);
		return;
	}

	/* Otherwise it opens from where it is. */
	home_open(server, progress, via);
}

/*
 * Closes App Home when it shows or is opening, the way its launcher does
 * (for the corner's swipe that was under way when Home opened).
 */
void
kwl_home_dismiss(
	struct kwl_server *server,
	const char *via)
{
	float progress;

	/* Closed, or already closing: nothing to do. */
	progress = kwl_home_progress(server);
	if (progress <= 0.0f && server->home_to <= 0.0f)
		return;
	if (server->home_moving && server->home_to <= 0.0f)
		return;

	/* Any press Home was following is over. */
	server->home_press = 0;
	server->home_press_moved = 0;
	server->home_dragging = 0;
	server->home_page_press = 0;
	server->home_page_dragging = 0;
	server->home_page_offset = 0;
	server->home_page_closing = 0;
	server->home_rise_press = 0;
	server->home_rise_dragging = 0;

	/* Succeeded: Home closes from where it is. */
	home_close(server, progress, via);
}

/*
 * Reads the applications' list once: on the file I/O thread, whose list
 * a later pass takes (Home shows no icons meanwhile), or here without it.
 */
static void
home_read_apps(
	struct kwl_server *server)
{
	struct home_read_job *job;
	int error;

	/* Read once, or being read. */
	if (home_apps_read || home_apps_reading)
		return;

	/* The file I/O thread reads the file and looks each program up. */
	job = calloc(1U, sizeof(*job));
	if (job != NULL) {
		error = kwl_io_file_submit(server, &job->lane, &home_read_ops, 0U);
		if (error == 0) {
			home_apps_reading = 1U;
			return;
		}

		/* Frees a job the thread did not take. */
		free(job);
	}

	/* Without the thread, or without memory for the job, it is read here. */
	memset(&home_list_here, 0, sizeof(home_list_here));
	home_list_read(&home_list_here);
	home_list_take(server, &home_list_here);
}

/*
 * Finds Home's application whose command is exactly the program at path, and
 * gives its name as Home's label shows it.  The list is read first if Home has
 * not read it (on the file I/O thread, so the first call may find nothing).
 * Returns 1 with the name in name[size], 0 without one.
 */
int
kwl_home_app_named(
	struct kwl_server *server,
	const char *path,
	char *name,
	size_t size)
{
	const char *label;
	unsigned index;
	int differs;

	/* Starts the read once; only a list already read can name it. */
	home_read_apps(server);
	if (!home_apps_read)
		return 0;

	/* The first application whose whole command is the path. */
	for (index = 0U; index < home_app_count; index++) {
		differs = strcmp(home_apps[index].command, path);
		if (differs != 0)
			continue;

		/* Succeeded: its name. */
		label = kl_tr(home_apps[index].name);
		(void)snprintf(name, size, "%s", label);
		return 1;
	}

	/* Not one of the applications. */
	return 0;
}

/*
 * Reads the applications' list: the file, or the built-in list when there
 * is none.  It touches only the list (the file I/O thread calls it).
 */
static void
home_list_read(
	struct home_list *list)
{
	char line[320];
	FILE *file;
	char *end;
	char *got;

	/* The file, a line an application; blank lines and # comments are skipped. */
	file = fopen(HOME_APPS_PATH, "r");
	if (file != NULL) {
		for (;;) {
			got = fgets(line, sizeof(line), file);
			if (got == NULL)
				break;

			/* The line without its newline; blank and comment lines are skipped. */
			end = strchr(line, '\n');
			if (end != NULL)
				*end = '\0';
			if (line[0] == '\0' || line[0] == '#')
				continue;
			home_parse_line(list, line);
		}

		/* The file is not needed again. */
		fclose(file);
	}

	/* Without a usable file, the desktop's applications (ws129-p010: Settings, and no test client). */
	if (list->count == 0U) {
		home_add_app(list, "Terminal", KEILAND_BINDIR "/terminal", "term shell console sh", 0x323a4eU, "terminal");
		home_add_app(list, "X terminal", "/bin/sh " KEILAND_LIBEXECDIR "/keiland-x11 " KEILAND_BINDIR "/zterm -geometry 80x24", "x11 xterm zterm", 0x4a4a78U, "xterm");
		home_add_app(list, "Gears", "/bin/sh " KEILAND_LIBEXECDIR "/keiland-x11 " KEILAND_BINDIR "/zgears --frames=0", "gears opengl glx x11 3d", 0xd05a3aU, "gears");
		home_add_app(list, "Files", KEILAND_BINDIR "/files", "files file manager folder finder browse", 0x2f7cf6U, "files");
		home_add_app(list, "Notes", KEILAND_BINDIR "/notes", "notes note notebook pen handwriting draw pdf", 0xe0a526U, "notes");
		home_add_app(list, "Settings", KEILAND_BINDIR "/settings", "settings preferences control panel system network wifi display sound wallpaper about", 0x6b7a8fU, "settings");
		home_add_app(list, "PDF Viewer", KEILAND_BINDIR "/pdfviewer", "pdf viewer document reader", 0xd9534fU, "pdf");
		home_add_app(list, "Image Viewer", KEILAND_BINDIR "/imageview", "image picture photo viewer png jpeg gif", 0x3fa36bU, "image");
		home_add_app(list, "Text Editor", KEILAND_BINDIR "/textedit", "text editor edit txt notepad write", 0x1f9e9aU, "text");
		home_add_app(list, "Browser", KEILAND_BINDIR "/browser", "browser web www html internet", 0x3a8fd8U, "browser");
	}
}

/*
 * Makes a list read Home's, on the event loop's thread: a login session
 * adds Lock Screen and Power Off (Log Out in its dialog) as the last icons.
 */
static void
home_list_take(
	struct kwl_server *server,
	struct home_list *list)
{
	int managed;

	/* A login's session locks (ws035-p102) and ends with Power Off's dialog (ws099-p037, Log Out in it), the last icons. */
	managed = 0;
	if (server->session)
		managed = kl_backend_session_managed(server->backend);
	if (managed)
		home_add_app(list, "Lock Screen", HOME_LOCK, "lock screen away", 0x5a6aa0U, "lock");
	if (server->session)
		home_add_app(list, "Power Off", HOME_POWER, "power off shut down shutdown restart reboot logout log out sign out exit session end", 0x6a7488U, "power");

	/* The list is Home's for the compositor's life, and the screen shows it. */
	memcpy(home_apps, list->apps, sizeof(home_apps));
	home_app_count = list->count;
	home_apps_read = 1U;
	server->dirty = 1;
}

/* Reads the list on the file I/O thread. */
static void
home_read_run(
	struct kwl_lane_job *lane_job)
{
	struct home_read_job *job;

	/* The file and each program looked up, into the job's list. */
	job = (struct home_read_job *)lane_job;
	home_list_read(&job->list);
}

/* Takes the list read, on the event loop's thread. */
static void
home_read_done(
	void *context,
	struct kwl_lane_job *lane_job)
{
	struct home_read_job *job;

	/* Home's list from now on. */
	job = (struct home_read_job *)lane_job;
	home_apps_reading = 0U;
	home_list_take(context, &job->list);
	printf("KWL HOME read apps=%u by=io-file\n", home_app_count);

	/* The record. */
	free(job);
}

/* Frees a read that did not run (the thread stopped before it). */
static void
home_read_drop(
	struct kwl_lane_job *lane_job)
{
	/* Nothing was read; the event loop has ended. */
	home_apps_reading = 0U;
	free(lane_job);
}

/*
 * Adds an application to a list, when there is room; its picture is named
 * as icons.c names it ("" for none).  It touches only the list.
 */
static void
home_add_app(
	struct home_list *list,
	const char *name,
	const char *command,
	const char *keywords,
	uint32_t rgb,
	const char *picture)
{
	struct home_app *app;
	unsigned index;
	int present;

	/* A full list takes no more. */
	if (list->count >= HOME_APPS_MAX)
		return;

	/* A name already shown keeps its first line; a later line is another place the same application may be. */
	for (index = 0U; index < list->count; index++) {
		if (strcmp(list->apps[index].name, name) == 0)
			return;
	}

	/* An application whose program or files are not on this system is not shown. */
	present = home_present(name, command);
	if (!present)
		return;

	/* The application's texts and its colour. */
	app = &list->apps[list->count];
	snprintf(app->name, sizeof(app->name), "%s", name);
	snprintf(app->command, sizeof(app->command), "%s", command);
	snprintf(app->keywords, sizeof(app->keywords), "%s", keywords);
	app->color[0] = (float)((rgb >> 16) & 0xffU) / 255.0f;
	app->color[1] = (float)((rgb >> 8) & 0xffU) / 255.0f;
	app->color[2] = (float)(rgb & 0xffU) / 255.0f;
	app->color[3] = 1.0f;

	/* The picture on its tile; a name icons.c does not know leaves the first letter. */
	app->picture = kwl_icon_named(picture);
	list->count++;
}

/*
 * Tells whether every absolute path in a command (its program, a script it
 * runs, a file it opens) is on this system; a missing one is logged.
 */
static int
home_present(
	const char *name,
	const char *command)
{
	char path[160];
	const char *word;
	size_t operator;
	size_t length;
	int missing;

	/* Each word, up to a space; a redirection or another shell operator ends the words that are looked at. */
	word = command;
	while (*word != '\0') {
		/* The word's length, and the next one. */
		length = strcspn(word, " ");
		operator = strcspn(word, "<>|;&");
		if (operator < length)
			break;
		if (word[0] == '/' && length < sizeof(path)) {
			memcpy(path, word, length);
			path[length] = '\0';
			missing = access(path, F_OK);
			if (missing != 0) {
				printf("KWL HOME skip name=%s missing=%s\n", name, path);
				return 0;
			}
		}

		/* Past the word and its spaces. */
		word += length;
		while (*word == ' ')
			word++;
	}

	/* Succeeded: everything it names is there. */
	return 1;
}

/* Reads one line of the list: name|command|keywords|RRGGBB|picture (the last three may be left out). */
static void
home_parse_line(
	struct home_list *list,
	char *line)
{
	static char empty[1];
	char *fields[5];
	char *bar;
	unsigned count;

	/* Splits the line at the bars; a field left out is empty. */
	fields[0] = line;
	fields[1] = empty;
	fields[2] = empty;
	fields[3] = empty;
	fields[4] = empty;
	count = 1U;
	while (count < 5U) {
		bar = strchr(fields[count - 1U], '|');
		if (bar == NULL)
			break;
		*bar = '\0';
		fields[count] = bar + 1;
		count++;
	}

	/* A line needs a name and a command. */
	if (count < 2U || fields[0][0] == '\0' || fields[1][0] == '\0')
		return;

	/* Succeeded: the application joins the list (grey without a colour, its first letter without a picture). */
	home_add_app(list, fields[0], fields[1], fields[2], home_hex(fields[3]), fields[4]);
}

/* Reads an RRGGBB colour; a malformed one is a mid grey. */
static uint32_t
home_hex(
	const char *text)
{
	unsigned long value;
	size_t length;
	char *end;

	/* Six hexadecimal digits and nothing more. */
	length = strlen(text);
	value = strtoul(text, &end, 16);
	if (end == text || *end != '\0' || length != 6U)
		return 0x707888U;

	/* Reports the colour. */
	return (uint32_t)value;
}

/*
 * Works out which applications show and where their icons go: a centred
 * grid of as many columns as the output has room for, its rows at the
 * bottom of the output under the band; without a search, pages side by
 * side (the first with fewer rows under the clock, home-grid.h), moved by
 * where the pages are (dragged or turning).  The plain look has no Power
 * Off and no Lock Screen (their dialogs are drawn by the glass look only),
 * and a search shows no more icons than a page has room for.
 */
static void
home_layout(
	struct kwl_server *server)
{
	struct kwl_home_grid grid;
	unsigned index;
	unsigned slot;
	unsigned searching;
	float position;
	int32_t x;
	int32_t y;
	unsigned found;
	unsigned rank;
	int placed;

	/* The applications the search finds (all, without one), the best found first and otherwise in the list's order. */
	home_shown_count = 0U;
	for (rank = 1U; rank <= HOME_RANKS; rank++) {
		for (index = 0U; index < home_app_count; index++) {
			/* The plain look has nowhere to show what the "@" commands open. */
			if (!server->glass && home_apps[index].command[0] == '@')
				continue;
			found = home_rank(&home_apps[index], server->home_query);
			if (found == rank)
				home_shown[home_shown_count++] = index;
		}
	}

	/* The grid of the output, and a search's one page of it. */
	home_grid_of(server, &grid);
	searching = 0U;
	if (server->home_query_length != 0U)
		searching = 1U;
	if (searching != 0U && home_shown_count > grid.page_count)
		home_shown_count = grid.page_count;

	/* The selection stays on something shown. */
	if (server->home_selected >= (int)home_shown_count)
		server->home_selected = (int)home_shown_count - 1;
	if (server->home_selected < 0 && home_shown_count != 0U)
		server->home_selected = 0;

	/* The pages: one while searching, else the first and as many more as the icons fill; the page shown is one of them. */
	home_pages = kwl_home_grid_pages(&grid, home_shown_count, searching);
	if (server->home_page >= home_pages)
		server->home_page = home_pages - 1U;

	/* Nothing shown, nothing to place. */
	if (home_shown_count == 0U)
		return;

	/* Where the pages are: the page shown, or between two while dragged or turning. */
	position = 0.0f;
	if (home_pages > 1U)
		position = home_page_position(server);

	/* Each icon's top-left corner; one without a place is put far off the output. */
	for (slot = 0U; slot < home_shown_count; slot++) {
		x = 0;
		y = 0;
		placed = kwl_home_grid_place(&grid, home_shown_count, home_pages, searching, slot, position, &x, &y);
		if (!placed) {
			x = -HOME_NO_PLACE;
			y = -HOME_NO_PLACE;
		}
		home_icon_x[slot] = x;
		home_icon_y[slot] = y;
	}
}

/*
 * Tells how well the search finds an application: 1 by a name's start (the
 * name in the desktop's language or the list's), 2 by the start of a word
 * of a name, 3 by the start of a keyword or of the program's name, 4 inside
 * a name and HOME_RANKS inside another of them; 0 when it is not found.  An
 * empty search finds everything alike.
 */
static unsigned
home_rank(
	const struct home_app *app,
	const char *query)
{
	const char *program;
	unsigned name;
	unsigned other;
	unsigned place;

	/* Nothing typed finds everything. */
	if (query[0] == '\0')
		return 1U;

	/* The names: the one under the icon, and the list's own (English). */
	name = home_contains(kl_tr(app->name), query);
	place = home_contains(app->name, query);
	if (name == 0U || (place != 0U && place < name))
		name = place;
	if (name == 1U || name == 2U)
		return name;

	/* The keywords, and the command from its last directory's end (what is before it is in every command). */
	other = home_contains(app->keywords, query);
	program = strrchr(app->command, '/');
	program = program != NULL ? program + 1 : app->command;
	place = home_contains(program, query);
	if (other == 0U || (place != 0U && place < other))
		other = place;
	if (other == 1U || other == 2U)
		return 3U;

	/* Inside a word of a name, then of the others. */
	if (name != 0U)
		return 4U;
	if (other != 0U)
		return HOME_RANKS;

	/* Not found. */
	return 0U;
}

/*
 * Tells where a text has the query, ignoring the case of letters: 1 at its
 * start, 2 at a word's, 3 elsewhere, the best of them; 0 nowhere.
 */
static unsigned
home_contains(
	const char *text,
	const char *query)
{
	size_t start;
	size_t index;
	unsigned best;
	char a;
	char b;

	/* Tries the query at each place of the text. */
	best = 0U;
	for (start = 0U; text[start] != '\0'; start++) {
		for (index = 0U; query[index] != '\0'; index++) {
			a = text[start + index];
			b = query[index];
			if (a >= 'A' && a <= 'Z')
				a = (char)(a - 'A' + 'a');
			if (b >= 'A' && b <= 'Z')
				b = (char)(b - 'A' + 'a');
			if (a != b)
				break;
		}

		/* Only where every character of the query matched. */
		if (query[index] != '\0')
			continue;

		/* At the start nothing is better; a word's start is better than its inside. */
		if (start == 0U)
			return 1U;
		if (text[start - 1U] == ' ')
			best = 2U;
		else if (best == 0U)
			best = 3U;
	}

	/* The best place, or none. */
	return best;
}

/* Returns the application whose icon (or label) is under a point, or -1. */
static int
home_icon_at(
	struct kwl_server *server,
	int32_t x,
	int32_t y)
{
	unsigned slot;

	/* Each icon's cell: the icon and its label under it. */
	home_layout(server);
	for (slot = 0U; slot < home_shown_count; slot++) {
		if (x < home_icon_x[slot] - 20 || x >= home_icon_x[slot] + HOME_ICON + 20)
			continue;
		if (y < home_icon_y[slot] || y >= home_icon_y[slot] + HOME_ICON + HOME_LABEL + 12)
			continue;
		return (int)home_shown[slot];
	}

	/* Nothing there. */
	return -1;
}

/* Draws one icon: its tile with its picture (or the name's first letter), the selection's ring, and the name under it. */
static void
home_draw_icon(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned slot,
	float opacity,
	float rise)
{
	const struct home_app *app;
	struct kwl_object *running;
	enum glass_size label_size;
	const char *label;
	struct glass_shape shape;
	float color[4];
	float size;
	float left;
	float top;
	float lighten;
	float floor;
	float spot;
	int32_t x;
	int32_t y;
	int32_t width;
	int over;

	/* Where the icon is (lower while it rises in), and whether the pointer is on it. */
	app = &home_apps[home_shown[slot]];
	x = home_icon_x[slot];
	y = home_icon_y[slot];
	over = 0;
	if (!home_neutral &&
	    server->pointer_x >= x && server->pointer_x < x + HOME_ICON &&
	    server->pointer_y >= y && server->pointer_y < y + HOME_ICON)
		over = 1;
	if (!home_neutral)
		kwl_hover_probe(server, x, y, HOME_ICON, HOME_ICON);
	y += (int32_t)(rise + 0.5f);

	/* The started application's icon grows as Home closes (about its centre). */
	size = (float)HOME_ICON;
	if (server->home_launch_app == (int)home_shown[slot] && server->home_to <= 0.0f)
		size = (float)HOME_ICON * (1.0f + 0.3f * (1.0f - opacity));
	left = (float)x - (size - (float)HOME_ICON) * 0.5f;
	top = (float)y - (size - (float)HOME_ICON) * 0.5f;

	/*
	 * An application with a picture is its banded tile with the picture cut
	 * out (ws128-p012), lighter under the pointer and without a shadow,
	 * which would show through the picture; the picture is a hole through
	 * to the desktop's wallpaper (ws099-p034b, the 2026-10-06 user
	 * decision; BUG-237 showed the blurred one).  Any other is its letter's
	 * tile.
	 */
	floor = (float)(home_icon_y[slot] + HOME_ICON + HOME_FLOOR_GAP);
	if (app->picture >= 0) {
		/* Brighter under the pointer: the tile whitened, its spotlight stronger. */
		lighten = 0.0f;
		spot = HOME_SPOT;
		if (over) {
			lighten = HOME_LIT;
			spot = HOME_SPOT_LIT;
		}

		if (kwl_glass_lite(server)) {
			/* The lite look draws the tile alone, its picture cut out to the dark ground: no spotlight, no wallpaper, no reflection. */
			glass_draw_app_tile(server, command, (unsigned)app->picture, left, top, size, opacity, lighten, GLASS_HOLE_GROUND);
		} else {
			/* Its spotlight on the floor behind it, the tile, its reflection under the floor. */
			home_draw_spotlight(server, command, left + size * 0.5f, floor, spot * opacity);
			glass_draw_app_tile(server, command, (unsigned)app->picture, left, top, size, opacity, lighten, GLASS_HOLE_WALLPAPER);
			glass_draw_app_tile_reflection(server, command, (unsigned)app->picture, left, floor + 2.0f, size, size * HOME_REFLECTION_HEIGHT, HOME_REFLECTION * opacity);
		}
	} else {
		home_draw_letter(server, command, app, x, y, left, top, size, over, opacity);
	}

	/* The selection (with the keyboard, or the first search result) has a blue ring. */
	if ((int)slot == server->home_selected && (server->home_query_length != 0U || server->home_selected > 0)) {
		glass_shape_init(&shape, (float)x - 5.0f, (float)y - 5.0f, (float)HOME_ICON + 10.0f, (float)HOME_ICON + 10.0f);
		shape.mode = MODE_RING;
		shape.radius = HOME_ICON_RADIUS + 5.0f;
		shape.soft = 2.5f;
		shape.color[0] = 0.25f;
		shape.color[1] = 0.52f;
		shape.color[2] = 0.98f;
		shape.color[3] = opacity;
		glass_shape_draw(server, command, &shape);
	}

	/* The name under the reflection, centred on the icon, white on the stage, in the desktop's language (the search keeps the English, WS158). */
	color[0] = 1.0f;
	color[1] = 1.0f;
	color[2] = 1.0f;
	color[3] = HOME_NAME_ALPHA * opacity;
	label = kl_tr(app->name);

	/* A name wider than its cell is written smaller, before it is cut. */
	label_size = SIZE_TITLE;
	width = glass_text_width(server, label_size, label);
	if (width > HOME_LABEL_WIDTH) {
		label_size = SIZE_BAR;
		width = glass_text_width(server, label_size, label);
	}

	/* Even so it keeps to the cell. */
	if (width > HOME_LABEL_WIDTH)
		width = HOME_LABEL_WIDTH;
	glass_draw_text(server, command, label_size, x + (HOME_ICON - width) / 2, y + HOME_ICON + HOME_LABEL, label, HOME_LABEL_WIDTH, color);

	/* An application that runs already has a short line under its name, as the bar's current application (BUG-232). */
	running = home_running_window(server, home_shown[slot]);
	if (running != NULL)
		glass_draw_solid(server, command, (float)(x + HOME_ICON / 2 - 4), (float)(y + HOME_ICON + HOME_LABEL + 7), 8.0f, 2.5f, 1.25f, color);
}

/*
 * Gives how far an icon (the order-th drawn) has come in (0 to 1), and how
 * far under its place it still is (rise, pixels): while Home opens or is
 * open, from its own start (HOME_CONTENT_STEP_MS after the one before it,
 * eased out over HOME_CONTENT_MS, BUG-225); while Home closes, or follows
 * a drag, as far as Home is open.
 */
static float
home_content(
	struct kwl_server *server,
	unsigned order,
	float progress,
	float *rise)
{
	uint64_t now;
	uint64_t start;
	float t;

	/* Closing, following a drag, or shown at once: with Home itself. */
	*rise = 0.0f;
	if (server->home_to <= 0.0f || server->home_dragging || server->home_content_ms == 0U)
		return progress;

	/* Not begun yet (kwl_home_tick asks for the frames until the last icon has come). */
	now = kwl_milliseconds();
	start = server->home_content_ms + (uint64_t)order * HOME_CONTENT_STEP_MS;
	if (now <= start) {
		*rise = HOME_CONTENT_RISE;
		return 0.0f;
	}

	/* On its way (1 - (1 - t)^3). */
	t = (float)(now - start) / (float)HOME_CONTENT_MS;
	if (t >= 1.0f)
		return 1.0f;
	t = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
	*rise = HOME_CONTENT_RISE * (1.0f - t);

	/* Succeeded: partly in. */
	return t;
}

/*
 * Tells whether an icon shown is still coming in after Home was asked to
 * open (home_content): 1 until the last one on the output has come.
 */
static int
home_content_coming(
	struct kwl_server *server,
	uint64_t now)
{
	uint64_t end;
	unsigned shown;
	unsigned slot;

	/* Closing, following a drag, or shown at once: the content goes with Home itself. */
	if (server->home_to <= 0.0f)
		return 0;
	if (server->home_dragging)
		return 0;
	if (server->home_content_ms == 0U)
		return 0;

	/*
	 * The icons on the output, which come in one after another (the floors
	 * and the clock with the first), laid out as the next frame draws them
	 * (a first frame may not have laid them out yet).
	 */
	home_layout(server);
	shown = 0U;
	for (slot = 0U; slot < home_shown_count; slot++) {
		if (home_icon_x[slot] + HOME_CELL_WIDTH < 0 || home_icon_x[slot] - HOME_CELL_WIDTH > (int32_t)server->width)
			continue;
		shown++;
	}

	/* The last of them has come HOME_CONTENT_MS after its start. */
	end = server->home_content_ms + HOME_CONTENT_MS;
	if (shown > 1U)
		end += (uint64_t)(shown - 1U) * HOME_CONTENT_STEP_MS;
	if (now < end)
		return 1;

	/* All of them have come. */
	return 0;
}

/*
 * Prepares Home's opening ahead, once the output shows (BUG-225): the
 * glyphs of the names in the desktop's language (any not in the printable
 * ASCII the atlas keeps are rendered on their first use, glass.c), so that
 * the first frame of the content waits for nothing.
 */
static void
home_prepare(
	struct kwl_server *server)
{
	const char *label;
	unsigned app;

	/* Once, after the list is read and the first frame (the glyphs' atlas is made by then). */
	if (home_prepared || home_app_count == 0U || server->frame == 0U)
		return;
	home_prepared = 1U;

	/* Each name's glyphs, by measuring it. */
	for (app = 0U; app < home_app_count; app++) {
		label = kl_tr(home_apps[app].name);
		(void)glass_text_width(server, SIZE_TITLE, label);
	}

	/* The log says it is done. */
	printf("KWL HOME prepared names=%u\n", home_app_count);
}

/*
 * Draws each row's glossy floor under its icons (ws099-p035b): a thin line
 * across the row's icons shown, fading out towards both ends.
 */
static void
home_draw_floors(
	struct kwl_server *server,
	struct kwl_list *command,
	float opacity)
{
	int32_t rows[HOME_APPS_MAX];
	int32_t lefts[HOME_APPS_MAX];
	int32_t rights[HOME_APPS_MAX];
	unsigned count;
	unsigned slot;
	unsigned row;
	int32_t x;

	/* The lite look draws no floors (their many pieces are the draws it saves). */
	if (kwl_glass_lite(server))
		return;

	/* The rows of the icons on the output: their tops, and the leftmost and rightmost icon of each. */
	count = 0U;
	for (slot = 0U; slot < home_shown_count; slot++) {
		x = home_icon_x[slot];
		if (x + HOME_ICON < 0 || x > (int32_t)server->width)
			continue;

		/* The row it is in, or a new one. */
		for (row = 0U; row < count; row++) {
			if (rows[row] == home_icon_y[slot])
				break;
		}

		/* A new row starts with this icon. */
		if (row == count) {
			rows[count] = home_icon_y[slot];
			lefts[count] = x;
			rights[count] = x + HOME_ICON;
			count++;
			continue;
		}

		/* A row known: wider. */
		if (x < lefts[row])
			lefts[row] = x;
		if (x + HOME_ICON > rights[row])
			rights[row] = x + HOME_ICON;
	}

	/* Each row's floor, a little wider than its icons, its pieces joined into few draws (batch.c, ws211-p003). */
	server->batch_floors = 1U;
	for (row = 0U; row < count; row++)
		home_draw_floor(server, command, (float)(lefts[row] - 36), (float)(rights[row] + 36), (float)(rows[row] + HOME_ICON + HOME_FLOOR_GAP), opacity);
	server->batch_floors = 0U;
}

/*
 * Draws one floor line from left to right at y: bright in the middle and
 * fading out at both ends (in HOME_FLOOR_BANDS pieces), a pixel above it
 * and two under it fainter, so it reads as a glossy edge.
 */
static void
home_draw_floor(
	struct kwl_server *server,
	struct kwl_list *command,
	float left,
	float right,
	float y,
	float opacity)
{
	static const float weights[4] = { 1.0f, 0.55f, 0.35f, 0.2f };
	static const float offsets[4] = { 0.0f, 1.0f, -1.0f, 2.0f };
	float color[4];
	float piece;
	float along;
	unsigned band;
	unsigned line;

	/* Each line of the edge, each piece along it. */
	piece = (right - left) / (float)HOME_FLOOR_BANDS;
	color[0] = 0.86f;
	color[1] = 0.90f;
	color[2] = 1.0f;
	for (line = 0U; line < 4U; line++) {
		for (band = 0U; band < HOME_FLOOR_BANDS; band++) {
			/* How far the piece's middle is from the line's middle (0 there, 1 at the ends), its brightness falling. */
			along = ((float)band + 0.5f) / (float)HOME_FLOOR_BANDS * 2.0f - 1.0f;
			if (along < 0.0f)
				along = -along;
			color[3] = HOME_FLOOR * weights[line] * (1.0f - along) * opacity;
			glass_draw_solid(server, command, left + piece * (float)band, y + offsets[line], piece, 1.0f, 0.0f, color);
		}
	}
}

/* Draws a tile's spotlight: a soft elliptic pool of white light on the floor behind it. */
static void
home_draw_spotlight(
	struct kwl_server *server,
	struct kwl_list *command,
	float middle,
	float floor,
	float strength)
{
	struct glass_shape shape;
	float half;

	/* An ellipse 1.6 tiles wide and 36 pixels tall, its middle 8 under the floor, softened by 8. */
	half = (float)HOME_ICON * 0.8f;
	glass_shape_init(&shape, middle - half, floor + 8.0f - 18.0f, 2.0f * half, 36.0f);
	shape.quad[0] -= 16.0f;
	shape.quad[1] -= 16.0f;
	shape.quad[2] += 32.0f;
	shape.quad[3] += 32.0f;
	shape.mode = MODE_SHADOW;
	shape.radius = 18.0f;
	shape.soft = 8.0f;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = strength;
	glass_shape_draw(server, command, &shape);
}

/*
 * Draws the tile of an application without a picture at (left, top), size
 * pixels a side (its place x, y when it is not growing): a soft shadow, its
 * rounded square in its colour shaded like lit glass (lighter under the
 * pointer), and the name's first letter.
 */
static void
home_draw_letter(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct home_app *app,
	int32_t x,
	int32_t y,
	float left,
	float top,
	float size,
	int over,
	float opacity)
{
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	struct glass_shape shape;
	float color[4];
	char letter[2];
	int32_t width;

	/* A soft shadow under the icon, except in the lite look, which draws none. */
	if (!kwl_glass_lite(server)) {
		glass_shape_init(&shape, left, top + 6.0f, size, size);
		shape.quad[0] -= 24.0f;
		shape.quad[1] -= 24.0f;
		shape.quad[2] += 48.0f;
		shape.quad[3] += 48.0f;
		shape.mode = MODE_SHADOW;
		shape.radius = HOME_ICON_RADIUS;
		shape.soft = 14.0f;
		shape.color[0] = 0.10f;
		shape.color[1] = 0.18f;
		shape.color[2] = 0.35f;
		shape.color[3] = 0.22f;
		shape.opacity = opacity;
		glass_shape_draw(server, command, &shape);
	}

	/* The icon's square in its colour, lighter under the pointer. */
	memcpy(color, app->color, sizeof(color));
	if (over) {
		color[0] = color[0] + (1.0f - color[0]) * HOME_LIT;
		color[1] = color[1] + (1.0f - color[1]) * HOME_LIT;
		color[2] = color[2] + (1.0f - color[2]) * HOME_LIT;
	}

	/* The square, shaded like lit glass and faded in with Home; in the lite look one plain rounded square. */
	color[3] = opacity;
	if (kwl_glass_lite(server))
		glass_draw_solid(server, command, left, top, size, size, HOME_ICON_RADIUS * size / (float)HOME_ICON, color);
	else
		home_draw_tile(server, command, left, top, size, color);

	/* The name's first letter, white and large, in the middle. */
	memcpy(color, white, sizeof(color));
	color[3] = opacity;
	letter[0] = app->name[0];
	letter[1] = '\0';
	width = glass_text_width(server, SIZE_ICON, letter);
	glass_draw_text(server, command, SIZE_ICON, x + (HOME_ICON - width) / 2, y + HOME_ICON / 2 + 13, letter, HOME_ICON, color);
}

/*
 * Draws an application's tile: its rounded square in its colour, in bands
 * whitened towards the top and darkened towards the bottom, and a faint
 * white rim.  Every band is cut by the whole square's rounded corners, so
 * the bands meet without seams.  color's alpha fades the whole tile.
 */
static void
home_draw_tile(
	struct kwl_server *server,
	struct kwl_list *command,
	float left,
	float top,
	float size,
	const float *color)
{
	struct glass_shape shape;
	float band_top;
	float band_bottom;
	float middle;
	float shade;
	int band;

	/* Each band, from the top. */
	for (band = 0; band < HOME_SHADE_BANDS; band++) {
		band_top = top + size * (float)band / (float)HOME_SHADE_BANDS;
		band_bottom = top + size * (float)(band + 1) / (float)HOME_SHADE_BANDS;
		middle = ((float)band + 0.5f) / (float)HOME_SHADE_BANDS;

		/* The rounded square as the shape, only this band of it drawn. */
		glass_shape_init(&shape, left, top, size, size);
		shape.quad[1] = band_top;
		shape.quad[3] = band_bottom - band_top;
		shape.mode = MODE_SOLID;
		shape.radius = HOME_ICON_RADIUS * size / (float)HOME_ICON;
		memcpy(shape.color, color, sizeof(shape.color));

		/* The upper half whitened, most at the top; the lower half darkened, most at the bottom. */
		if (middle < 0.5f) {
			shade = HOME_SHADE_LIGHT * (1.0f - middle / 0.5f);
			shape.color[0] = color[0] + (1.0f - color[0]) * shade;
			shape.color[1] = color[1] + (1.0f - color[1]) * shade;
			shape.color[2] = color[2] + (1.0f - color[2]) * shade;
		} else {
			shade = HOME_SHADE_DARK * ((middle - 0.5f) / 0.5f);
			shape.color[0] = color[0] * (1.0f - shade);
			shape.color[1] = color[1] * (1.0f - shade);
			shape.color[2] = color[2] * (1.0f - shade);
		}

		/* The band, over the shadow. */
		glass_shape_draw(server, command, &shape);
	}

	/* The faint white rim of lit glass. */
	glass_shape_init(&shape, left, top, size, size);
	shape.mode = MODE_RING;
	shape.radius = HOME_ICON_RADIUS * size / (float)HOME_ICON;
	shape.soft = 1.0f;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = HOME_RIM_ALPHA * color[3];
	glass_shape_draw(server, command, &shape);
}

/*
 * Draws the search text at the top, on a faint pill (no search box).  In
 * kana input a block follows the text (the search's cursor is always at its
 * end), the composed one included when its cursor is at its end; a cursor
 * inside the composed text is drawn with it (compose-text.c).  Nothing else
 * draws a cursor here.
 */
static void
home_draw_search(
	struct kwl_server *server,
	struct kwl_list *command,
	float opacity)
{
	static const float pill[4] = { 1.0f, 1.0f, 1.0f, 0.55f };
	static const float ink[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	struct kwl_compose_place place;
	float color[4];
	int32_t width;
	int32_t typed;
	int32_t composed;
	int32_t cell;
	int32_t x;
	int32_t y;
	int kana;

	/* The text's width with the one being composed after it, and the pill a little wider, centred under the system bar. */
	typed = glass_text_width(server, SIZE_SEARCH, server->home_query);
	composed = glass_text_width(server, SIZE_SEARCH, server->home_preedit);
	width = typed + composed;
	x = ((int32_t)server->width - width) / 2;
	y = KWL_GLASS_BAR + 44;

	/* Kana input draws a block, by the compositor's own field's mode. */
	kana = 0;
	if (server->ime != NULL && server->ime->field_mode == KWL_IME_MODE_KANA)
		kana = 1;

	/*
	 * The block of kana input, one full-width character after the text typed
	 * and composed; the pill covers it, the text stays.  An empty search has
	 * none, unless a text is composed with its cursor at the end.
	 */
	cell = 0;
	if (kana && server->home_preedit[0] == '\0') {
		if (server->home_query_length != 0U)
			cell = HOME_SEARCH_EM;
	} else if (kana && server->home_preedit_range.caret) {
		if (server->home_preedit_range.begin == strlen(server->home_preedit))
			cell = HOME_SEARCH_EM;
	}

	/* The pill behind what is shown, faded with Home. */
	memcpy(color, pill, sizeof(color));
	color[3] = pill[3] * opacity;
	glass_draw_solid(server, command, (float)(x - 22), (float)y, (float)(width + cell + 44), 40.0f, 20.0f, color);

	/* The text itself, and the composed text after it on its ground. */
	memcpy(color, ink, sizeof(color));
	color[3] = opacity;
	glass_draw_text(server, command, SIZE_SEARCH, x, y + 28, server->home_query, (int32_t)server->width, color);
	if (cell > 0)
		glass_draw_solid(server, command, (float)(x + typed + composed), (float)(y + 28 - 17), (float)cell, 19.0f, 0.0f, color);

	/* The composed text after the search, on its ground. */
	if (composed > 0) {
		place.size = SIZE_SEARCH;
		place.x = x + typed;
		place.baseline = y + 28;
		place.room = (int32_t)server->width - (x + typed);
		place.ground_above = 19;
		place.ground_height = 25;
		place.caret_above = 17;
		place.caret_height = 19;
		place.kana = kana;
		(void)kwl_compose_text_draw(server, command, &place, server->home_preedit, &server->home_preedit_range, color);
	}
}

/* Opens Home, from where it is now. */
static void
home_open(
	struct kwl_server *server,
	float from,
	const char *via)
{
	/* The search starts empty, the first application selected. */
	server->home_query_length = 0U;
	server->home_query[0] = '\0';
	server->home_preedit[0] = '\0';
	server->home_selected = (int)home_page_first(server, server->home_page);
	server->home_launch_app = -1;
	server->home_page_press = 0;
	server->drag = NULL;

	/*
	 * The content comes forward with Home itself, as one picture (the icons
	 * no longer come in one after another: ws211-p002, the 2026-10-12 user
	 * decision).  The first frames of the stage and the content are logged
	 * (the time from the request).
	 */
	server->home_asked_ms = kwl_milliseconds();
	server->home_content_ms = 0U;
	home_content_rising = 0U;
	server->home_cover_logged = 0U;
	server->home_content_logged = 0U;
	printf("KWL HOME open via=%s at_ms=%llu\n", via, (unsigned long long)kwl_milliseconds());
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_NONE, "home");
	kwl_transition_request(server, "home-open");
	home_settle(server, from, 1.0f);
}

/* Closes Home, from where it is now; the search is forgotten. */
static void
home_close(
	struct kwl_server *server,
	float from,
	const char *via)
{
	/* The search goes with it. */
	server->home_query_length = 0U;
	server->home_query[0] = '\0';
	server->home_preedit[0] = '\0';
	printf("KWL HOME close via=%s at_ms=%llu\n", via, (unsigned long long)kwl_milliseconds());
	kwl_transition_request(server, "home-close");

	/* What Home shows may have changed while it was open (its page): its picture's key is made again (layer-cache.c). */
	server->home_picture_stale = 1U;
	home_settle(server, from, 0.0f);
}

/* Starts the animation from one position to another. */
static void
home_settle(
	struct kwl_server *server,
	float from,
	float to)
{
	/*
	 * The plain look has no animation (its frames are costly): Home is
	 * where it goes at once, and the input method serves the search or the
	 * application as it does for the glass look.
	 */
	if (!server->glass) {
		server->home_from = from;
		server->home_to = to;
		server->home = to;
		server->home_moving = 0;
		server->home_start_pending = 0U;
		server->dirty = 1;
		kwl_ime_field_changed(server);
		home_settled_log(server, to > 0.0f);
		return;
	}

	/* The animation's ends and its start; the frames follow in kwl_home_tick. */
	server->home_from = from;
	server->home_to = to;
	server->home_start_ms = kwl_milliseconds();
	server->home_start_pending = 1U;
	server->home_moving = 1;
	server->dirty = 1;

	/* The input method serves the search while Home is to be open, an application's text input otherwise (ws090-p022). */
	kwl_ime_field_changed(server);
}

/*
 * Starts an application with /bin/sh -c, with the compositor's socket in
 * its environment, or switches to it when it runs already (BUG-232).
 * Returns 1 when Home was closed by it (the switch), 0 when the caller
 * closes Home.
 */
static int
home_launch(
	struct kwl_server *server,
	unsigned app)
{
	struct kwl_object *running;
	unsigned slot;
	char *name;
	int differs;
	int error;

	/* Lock Screen locks the session (App Home closes behind it). */
	differs = strcmp(home_apps[app].command, HOME_LOCK);
	if (differs == 0) {
		(void)kwl_lock(server, "home");
		return 0;
	}

	/*
	 * Power Off: its dialog over the desktop (Power Off, Restart, Log Out,
	 * Cancel; power-dialog.c), Home closing behind.  Its Log Out ends the
	 * session as this icon did before (handoff.c).
	 */
	differs = strcmp(home_apps[app].command, HOME_POWER);
	if (differs == 0) {
		kwl_power_dialog_open(server, "home");
		return 0;
	}

	/*
	 * An application that runs already is not started again (BUG-232, the
	 * 2026-10-06 user request): its latest window comes to the front (its
	 * desktop shown, back from minimized, as the layout mode is) and Home
	 * closes.
	 */
	running = home_running_window(server, app);
	if (running != NULL) {
		printf("KWL HOME switch name=%s surface=%u client=%llu\n", home_apps[app].name, running->id, (unsigned long long)running->client->number);
		kwl_glass_activate(server, running, "home");
		return 1;
	}

	/* The application, in its own session with the compositor's socket. */
	name = strdup(home_apps[app].name);
	error = kwl_spawn(server, home_apps[app].command, home_launched, name);
	if (error != 0) {
		printf("KWL HOME launch name=%s error=%d\n", home_apps[app].name, error);
		free(name);
		return 0;
	}

	/* Its icon grows as Home closes, and its first window will grow out of the icon's place. */
	server->home_launch_app = (int)app;
	server->home_launching = 0;
	for (slot = 0U; slot < home_shown_count; slot++) {
		if (home_shown[slot] != app)
			continue;
		server->home_launching = 1;
		server->home_launch_ms = kwl_milliseconds();
		server->home_launch_rect[0] = home_icon_x[slot];
		server->home_launch_rect[1] = home_icon_y[slot];
		server->home_launch_rect[2] = HOME_ICON;
		server->home_launch_rect[3] = HOME_ICON;

		/* A window that never comes is forgotten on the timer. */
		if (home_launch_timer.fire == NULL)
			kwl_timer_init(&home_launch_timer, "home-launch", home_launch_fired);
		kwl_timer_set(server, &home_launch_timer, server->home_launch_ms + HOME_LAUNCH_FORGET_MS + 1U);
	}

	/* Succeeded: the application is starting (home_launched logs it). */
	return 0;
}

/* Logs an application's start from Home (its name, the job's copy, and its process ID or the failure). */
static void
home_launched(
	struct kwl_server *server,
	pid_t pid,
	int error,
	void *context)
{
	char *name;

	/* The line the tests read, then the name's copy goes. */
	(void)server;
	name = context;
	if (error != 0)
		printf("KWL HOME launch name=%s error=%d\n", name != NULL ? name : "?", error);
	else
		printf("KWL HOME launch name=%s pid=%d\n", name != NULL ? name : "?", (int)pid);
	free(name);
}

/*
 * Opens an application of the list by its name from elsewhere than Home
 * (ws155-p004: the system bar's clock opens Calendar): started, or its
 * window brought to the front when it runs already (running says which,
 * for the arrangement it may join, ws181-p009).  Its first window does
 * not grow out of an icon.  Returns 0, or ENOENT for a name the list does
 * not have.
 */
int
kwl_home_open_app(
	struct kwl_server *server,
	const char *name,
	const char *via,
	int *running)
{
	unsigned index;
	int same;
	int switched;

	/* The list (read once); while the file I/O thread reads it, the request is refused for now. */
	home_read_apps(server);
	if (home_apps_reading) {
		*running = 0;
		printf("KWL HOME open name=%s via=%s error=%d\n", name, via, EAGAIN);
		return EAGAIN;
	}

	/* The application of the name. */
	for (index = 0U; index < home_app_count; index++) {
		same = strcmp(home_apps[index].name, name);
		if (same != 0)
			continue;

		/* Started or brought to the front (switched), not growing from an icon of Home. */
		printf("KWL HOME open name=%s via=%s\n", name, via);
		switched = home_launch(server, index);
		server->home_launching = 0;
		*running = switched;
		return 0;
	}

	/* Not in the list (an image without it): the user is told, as nothing opens. */
	*running = 0;
	printf("KWL HOME open name=%s via=%s error=%d\n", name, via, ENOENT);
	home_tell_missing(server, name);
	return ENOENT;
}

/* Tells with a notification that the application the clock opens is not installed, once while the last such one is not over. */
static void
home_tell_missing(
	struct kwl_server *server,
	const char *name)
{
	static uint32_t told;
	const struct kwl_notification *last;

	/* One still waiting or on the screen says it already. */
	last = kwl_notify_find(kwl_notify_model(), told);
	if (told != 0U && last != NULL && last->where != KWL_NOTIFY_LOGGED)
		return;

	/* Which application, and that it is not here. */
	told = kwl_notify_system_post(server, kl_tr(name), kl_tr("This app is not installed."), 0U, NULL);
}

/*
 * Finds the latest window (the highest map order, on any desktop) of an
 * application of the list that runs already: a window whose application ID
 * has the application's picture (icons.c) and is not the name of another
 * application's program, or for an application without a picture the name of
 * its program (the command's first word's last part, not a shell).  Returns
 * NULL when it does not run.
 */
static struct kwl_object *
home_running_window(
	struct kwl_server *server,
	unsigned app)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	struct kwl_object *found;
	char program[64];
	int picture;
	int other;
	int same;

	/* The program's name, which an application without a picture is found by. */
	home_program(app, program, sizeof(program));

	/* Every shown toplevel window of every client: the latest one of the application. */
	found = NULL;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			/* A mapped window with an application ID, not a dialog or a sheet. */
			if (surface->kind != KWL_SURFACE || surface->dead || !surface->mapped)
				continue;
			if (surface->role == NULL || surface->cursor_role || surface->parent_window != NULL)
				continue;
			if (surface->app_id[0] == '\0')
				continue;

			/* The application's: by its picture, or by its program's name (a shell starts many). */
			if (home_apps[app].picture >= 0) {
				picture = kwl_icon_for_app_id(surface->app_id);
				if (picture != home_apps[app].picture)
					continue;

				/* Two applications may share a picture (Files and Remote Files). */
				other = home_window_is_other(app, surface->app_id);
				if (other)
					continue;
			} else {
				same = strcmp(surface->app_id, program);
				if (same != 0)
					continue;
				same = strcmp(program, "sh");
				if (same == 0)
					continue;
			}

			/* The latest. */
			if (found == NULL || surface->map_order > found->map_order)
				found = surface;
		}
	}

	/* Succeeded: the window, or NULL. */
	return found;
}

/*
 * Reports whether an application ID is the program's name of another
 * application of the list, and not of this one.
 */
static int
home_window_is_other(
	unsigned app,
	const char *app_id)
{
	char program[64];
	unsigned index;
	int differs;

	/* The application's own window. */
	home_program(app, program, sizeof(program));
	differs = strcmp(app_id, program);
	if (differs == 0)
		return 0;

	/* A window of another application of the list. */
	for (index = 0U; index < home_app_count; index++) {
		home_program(index, program, sizeof(program));
		differs = strcmp(app_id, program);
		if (differs == 0)
			return 1;
	}

	/* No application's name: the picture alone says whose it is. */
	return 0;
}

/* Copies the name of an application's program: the command's first word, after its last slash. */
static void
home_program(
	unsigned app,
	char *program,
	size_t size)
{
	const char *start;
	size_t length;

	/* The command's first word. */
	length = strcspn(home_apps[app].command, " ");
	(void)snprintf(program, size, "%.*s", (int)length, home_apps[app].command);

	/* What follows its last slash. */
	start = strrchr(program, '/');
	if (start != NULL)
		memmove(program, start + 1, strlen(start + 1) + 1U);
}

/* Lays the icons out again for a changed search, selects the first result and says what was found. */
static void
home_search_changed(
	struct kwl_server *server)
{
	unsigned slot;
	char room[TYPED_LOG_ROOM];
	const char *said;

	/* The first result is selected; the input method serving the search hears its new text (ws090-p022). */
	server->home_selected = 0;
	home_layout(server);
	server->dirty = 1;
	kwl_ime_field_changed(server);

	/* The search and its results, for whoever reads the log: the query only when asked for. */
	said = typed_log_text(room, server->home_query);
	printf("KWL HOME search query=\"%s\" results=%u", said, home_shown_count);
	for (slot = 0U; slot < home_shown_count; slot++)
		printf(" [%s]", home_apps[home_shown[slot]].name);
	printf("\n");
	home_log_icons();
}

/*
 * Logs that Home has opened (with where its icons are) or closed, where
 * the animation of the glass look ends and where the plain look's change
 * happens at once.
 */
static void
home_settled_log(
	struct kwl_server *server,
	int opened)
{
	/* Opened: the layout is made again for the log, as the next frame has it. */
	if (opened) {
		home_layout(server);
		printf("KWL HOME opened apps=%u pages=%u page=%u at_ms=%llu\n", home_shown_count, home_pages, server->home_page + 1U, (unsigned long long)kwl_milliseconds());
		home_log_icons();
		return;
	}

	/* Closed. */
	printf("KWL HOME closed at_ms=%llu\n", (unsigned long long)kwl_milliseconds());
}

/* Says where each icon shown is (its centre), for whoever reads the log (the tests click there). */
static void
home_log_icons(void)
{
	unsigned slot;

	/* One line an icon. */
	for (slot = 0U; slot < home_shown_count; slot++)
		printf("KWL HOME icon name=\"%s\" x=%d y=%d\n", home_apps[home_shown[slot]].name, home_icon_x[slot] + HOME_ICON / 2, home_icon_y[slot] + HOME_ICON / 2);
}

/* Eases an animation: quick at first, settling gently (cubic ease-out). */
static float
home_ease(
	float t)
{
	float remaining;

	/* 1 - (1 - t)^3. */
	remaining = 1.0f - t;
	return 1.0f - remaining * remaining * remaining;
}

/* Returns where the pages are, as a page number: the page shown, dragged by the pointer, or turning. */
static float
home_page_position(
	struct kwl_server *server)
{
	uint64_t elapsed;
	float t;

	/* Dragged: the page shown, moved by the drag (a drag to the left brings the next page). */
	if (server->home_page_dragging && server->home_page_offset != 0)
		return (float)server->home_page - (float)server->home_page_offset / (float)server->width;

	/* Settled on the page. */
	if (!server->home_page_moving)
		return (float)server->home_page;

	/* Turning: eased from where the pages were to the page. */
	elapsed = kwl_milliseconds() - server->home_page_start_ms;
	t = (float)elapsed / (float)HOME_PAGE_MS;
	if (t > 1.0f)
		t = 1.0f;
	return server->home_page_from + (server->home_page_to - server->home_page_from) * home_ease(t);
}

/* Turns to a page (clamped to those there are), from where the pages are now. */
static void
home_page_turn(
	struct kwl_server *server,
	int target,
	const char *via)
{
	float from;

	/* The pages there are, and the page asked for among them. */
	home_layout(server);
	if (target < 0)
		target = 0;
	if (target >= (int)home_pages)
		target = (int)home_pages - 1;

	/* From where the pages are (the drag's or the turn's place) to the page. */
	from = home_page_position(server);
	server->home_page = (unsigned)target;
	server->home_page_from = from;
	server->home_page_to = (float)target;
	server->home_page_start_ms = kwl_milliseconds();
	server->home_page_moving = 1;
	server->home_page_offset = 0;
	server->dirty = 1;
	printf("KWL HOME page page=%u pages=%u via=%s\n", server->home_page + 1U, home_pages, via);

	/* The plain look has no slide: the page is where it goes at once, and the log says so as the tick does. */
	if (!server->glass) {
		server->home_page_moving = 0;
		server->home_page_from = (float)target;
		server->home_page_to = (float)target;
		home_layout(server);
		printf("KWL HOME page settled page=%u pages=%u\n", server->home_page + 1U, home_pages);
		home_log_icons();
	}
}

/*
 * Ends a press on Home: a drag mostly down closes Home when it went far
 * enough (WS181), one mostly up turns nothing, a sideways drag turns to the next or the page before when it went
 * an eighth of the output (HOME_PAGE_TURN, else back), and a press that did not move starts
 * the application under it when it is still there.
 */
static void
home_page_release(
	struct kwl_server *server,
	float progress)
{
	unsigned axis;
	int32_t dx;
	int32_t dy;
	int closed;
	int app;

	/* The press is over. */
	server->home_page_press = 0;
	dx = server->pointer_x - server->home_page_start_x;
	dy = server->pointer_y - server->home_page_start_y;

	/* A drag down closes Home when it went far enough, and Home opens again otherwise. */
	if (server->home_page_closing) {
		server->home_page_closing = 0;
		server->home_page_dragging = 0;
		server->home_dragging = 0;
		if ((float)dy >= HOME_RISE_DISTANCE * HOME_THRESHOLD) {
			home_close(server, server->home_drag, "pull-down");
		} else {
			printf("KWL HOME close back\n");
			home_settle(server, server->home_drag, 1.0f);
		}

		/* The drag was Home's closing. */
		return;
	}

	/* A drag mostly up turns no page: the pages go back to where they were. */
	axis = kwl_edge_drag_axis(dx, dy);
	if (server->home_page_dragging && axis == KWL_EDGE_DRAG_NONE) {
		home_page_turn(server, (int)server->home_page, "drag");
		server->home_page_dragging = 0;
		return;
	}

	/* A sideways drag turns the page, or goes back. */
	if (server->home_page_dragging) {
		server->home_page_dragging = 0;
		if (dx <= -(int32_t)server->width / HOME_PAGE_TURN) {
			home_page_turn(server, (int)server->home_page + 1, "drag");
		} else if (dx >= (int32_t)server->width / HOME_PAGE_TURN) {
			home_page_turn(server, (int)server->home_page - 1, "drag");
		} else {
			home_page_turn(server, (int)server->home_page, "drag");
		}

		/* The drag was a page turn. */
		return;
	}

	/* A click on an icon starts its application; Home closes. */
	app = home_icon_at(server, server->pointer_x, server->pointer_y);
	if (app >= 0 && app == server->home_page_app) {
		closed = home_launch(server, (unsigned)app);
		if (!closed)
			home_close(server, progress, "launch");
	}
}

/* Ends a swipe up from the bottom edge of the desktop: far enough up, Home opens; otherwise the desktop comes back down. */
static void
home_rise_release(
	struct kwl_server *server)
{
	/* The press is over; one that never moved does nothing. */
	server->home_rise_press = 0;
	if (!server->home_rise_dragging)
		return;
	server->home_rise_dragging = 0;
	server->home_dragging = 0;

	/* Far enough up: Home opens from where the swipe left it. */
	if (server->home_drag >= HOME_THRESHOLD) {
		home_open(server, server->home_drag, "edge");
		return;
	}

	/* Not far enough: the desktop comes back down. */
	printf("KWL HOME rise back\n");
	home_settle(server, server->home_drag, 0.0f);
}

/*
 * Decides what a drag on Home is once it has gone HOME_PAGE_START (WS181):
 * mostly sideways it turns the pages, mostly down it brings the desktop
 * back over Home (Home follows the pointer closing), mostly up it does
 * nothing.
 */
static void
home_page_follow(
	struct kwl_server *server,
	int32_t dx,
	int32_t dy)
{
	unsigned axis;

	/* Which way the drag went (edge.c). */
	axis = kwl_edge_drag_axis(dx, dy);

	/* Sideways at least as far as down or up: the pages. */
	if (axis == KWL_EDGE_DRAG_PAGES) {
		printf("KWL HOME page drag\n");
		return;
	}

	/* Up: nothing. */
	if (axis == KWL_EDGE_DRAG_NONE)
		return;

	/* Down: Home follows the pointer, closing. */
	server->home_page_closing = 1;
	server->home_dragging = 1;
	server->home_moving = 0;
	server->home_drag = 1.0f;
	printf("KWL HOME close drag\n");
}

/* Draws the pages' dots at the bottom centre, the page shown in the accent the user chose (for the stage's dark ground). */
static void
home_draw_dots(
	struct kwl_server *server,
	struct kwl_list *command,
	float opacity)
{
	static const float other[4] = { 1.0f, 1.0f, 1.0f, 0.32f };
	float current[4];
	float color[4];
	float left;
	float y;
	unsigned page;

	/* The page shown's colour (App Home keeps its colours, the stage is always dark). */
	kwl_accent_colour(server, 1, KWL_ACCENT_FILL, 1.0f, current);

	/* A dot a page, 18 px apart, centred. */
	left = ((float)server->width - (float)(home_pages - 1U) * 18.0f) * 0.5f - 4.0f;
	y = (float)server->height - 44.0f;
	for (page = 0U; page < home_pages; page++) {
		memcpy(color, other, sizeof(color));
		if (page == server->home_page)
			memcpy(color, current, sizeof(color));
		color[3] *= opacity;
		glass_draw_solid(server, command, left + (float)page * 18.0f, y, 8.0f, 8.0f, 4.0f, color);
	}
}

/* Selects an application shown (clamped), and turns to its page when it is on another. */
static void
home_select(
	struct kwl_server *server,
	int selected)
{
	unsigned page;

	/* One of those shown. */
	home_layout(server);
	if (selected >= (int)home_shown_count)
		selected = (int)home_shown_count - 1;
	if (selected < 0)
		selected = 0;
	server->home_selected = selected;
	server->dirty = 1;

	/* Its page, when there are pages. */
	if (home_pages <= 1U)
		return;
	page = home_page_of(server, (unsigned)selected);
	if (page != server->home_page)
		home_page_turn(server, (int)page, "select");
}

/* The top of the band over the grid: the plain look's bar, nothing for the glass look (which draws its own bar over Home). */
static int32_t
home_top(
	const struct kwl_server *server)
{
	/* The glass look's Home takes the whole output. */
	if (server->glass)
		return 0;

	/* The plain look's bar keeps its band, under which Home's grid goes. */
	return kwl_plain_bar_top(server);
}

/* Makes the grid of the output's size under the band. */
static void
home_grid_of(
	const struct kwl_server *server,
	struct kwl_home_grid *grid)
{
	/* The grid is made again where it is wanted: it follows the output's size and the look, which change. */
	kwl_home_grid_make((int32_t)server->width, (int32_t)server->height, home_top(server), grid);
}

/* The page an icon's slot is on. */
static unsigned
home_page_of(
	const struct kwl_server *server,
	unsigned slot)
{
	struct kwl_home_grid grid;

	/* The grid's rule: the first page holds fewer icons than the others. */
	home_grid_of(server, &grid);
	return kwl_home_grid_page_of(&grid, slot);
}

/* The slot of a page's first icon. */
static unsigned
home_page_first(
	const struct kwl_server *server,
	unsigned page)
{
	struct kwl_home_grid grid;

	/* The grid's rule. */
	home_grid_of(server, &grid);
	return kwl_home_grid_page_first(&grid, page);
}

/*
 * Draws the first page's clock (ws181-p006, the 2026-10-07 UAT: Home has
 * a clock, the place to rest): the time, large, and the long date under
 * it, in the middle of the space over the first page's icons, moving with
 * the first page.  A search has no clock.
 */
static void
home_draw_clock(
	struct kwl_server *server,
	struct kwl_list *command,
	float opacity)
{
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 0.96f };
	static const float soft[4] = { 1.0f, 1.0f, 1.0f, 0.72f };
	struct kwl_home_grid grid;
	char text[64];
	char date[64];
	float position;
	float colour[4];
	int32_t shift;
	int32_t middle;
	int32_t baseline;
	int32_t width;

	/* A search, or the content not shown yet, has no clock. */
	if (server->home_query_length != 0U || server->home_preedit[0] != '\0')
		return;
	if (opacity <= 0.0f)
		return;

	/* An output with no room over the first page's icons has no clock either. */
	home_grid_of(server, &grid);
	if (!grid.clock_shown)
		return;

	/* The first page's place: off the output while another page is shown. */
	position = 0.0f;
	if (home_pages > 1U)
		position = home_page_position(server);
	shift = (int32_t)((0.0f - position) * (float)server->width);
	middle = (int32_t)server->width / 2 + shift;

	/* The middle of the space between the band and the first page's icons. */
	baseline = grid.clock_baseline;

	/* The time now, large, centred. */
	home_clock_texts(text, sizeof(text), date, sizeof(date));
	memcpy(colour, white, sizeof(colour));
	colour[3] *= opacity;
	width = glass_text_width(server, SIZE_CLOCK, text);
	glass_draw_text(server, command, SIZE_CLOCK, middle - width / 2, baseline, text, (int32_t)server->width, colour);

	/* The long date under it. */
	memcpy(text, date, sizeof(text));
	memcpy(colour, soft, sizeof(colour));
	colour[3] *= opacity;
	width = glass_text_width(server, SIZE_SEARCH, text);
	glass_draw_text(server, command, SIZE_SEARCH, middle - width / 2, baseline + 46, text, (int32_t)server->width, colour);
}

/*
 * Gives the first page's clock texts for the time now: the time (%H:%M) and
 * the long date in the desktop's language.
 */
static void
home_clock_texts(
	char *time_text,
	size_t time_size,
	char *date_text,
	size_t date_size)
{
	struct tm local;
	time_t now;

	/* The time now, in the local zone. */
	now = time(NULL);
	memset(&local, 0, sizeof(local));
	(void)localtime_r(&now, &local);

	/* The two texts. */
	(void)strftime(time_text, time_size, "%H:%M", &local);
	kwl_language_date(&local, KWL_LANGUAGE_DATE_LONG, date_text, date_size);
}

/* Adds bytes to a 64-bit FNV-1a hash. */
static uint64_t
home_hash(
	uint64_t hash,
	const void *bytes,
	size_t length)
{
	const uint8_t *byte;
	size_t index;

	/* Each byte in turn. */
	byte = bytes;
	for (index = 0; index < length; index++) {
		hash ^= byte[index];
		hash *= 1099511628211ULL;
	}

	/* The hash with the bytes. */
	return hash;
}

/*
 * Gives the key of what Home's picture shows (ws211-p002, design version
 * 4): the applications' names in the desktop's language, the pages and the
 * page shown, which applications run, the selection Home opens with (the
 * page's first application), the dots' accent, the wallpaper seen through
 * the pictures' holes, the output's size and whether the tiles are drawn.
 * A picture drawn with another key is stale.  Neither the pointer (no icon
 * is lit in it), the search (empty as Home opens) nor the clock (drawn over
 * it) is in it.  It is made only when something it shows may have changed
 * (home_picture_stale, layer-cache.c), as it reads every client's windows.
 */
uint64_t
kwl_home_picture_key(
	struct kwl_server *server)
{
	const char *label;
	uint64_t hash;
	uint32_t values[8];
	unsigned running;
	unsigned slot;

	/* The applications and their places, as the next drawing has them. */
	home_read_apps(server);
	home_layout(server);
	hash = 14695981039346656037ULL;

	/* Each shown application's name in the desktop's language, and whether it runs. */
	for (slot = 0U; slot < home_shown_count; slot++) {
		label = kl_tr(home_apps[home_shown[slot]].name);
		hash = home_hash(hash, label, strlen(label) + 1U);
		running = home_running_window(server, home_shown[slot]) != NULL ? 1U : 0U;
		hash = home_hash(hash, &running, sizeof(running));
	}

	/* The pages, the selection, the accent, the wallpaper, the output and the tiles. */
	values[0] = home_shown_count;
	values[1] = home_pages;
	values[2] = server->home_page;
	values[3] = home_page_first(server, server->home_page);
	values[4] = (uint32_t)server->accent;
	values[5] = glass_wallpaper_version(server);
	values[6] = (server->width << 16) ^ server->height;
	values[7] = glass_tiles_ready(server);
	hash = home_hash(hash, values, sizeof(values));

	/* Succeeded: the key. */
	return hash;
}

/* Forgets a launch whose window never came within HOME_LAUNCH_FORGET_MS. */
static void
home_launch_fired(
	void *context,
	struct kwl_timer *timer)
{
	struct kwl_server *server;
	uint64_t now;

	/* Only this part's own timer comes here. */
	(void)timer;

	/* Only a launch still waited for. */
	server = context;
	if (!server->home_launching)
		return;

	/* A later launch's time is not over yet: the timer comes back then. */
	now = kwl_milliseconds();
	if (now - server->home_launch_ms <= HOME_LAUNCH_FORGET_MS) {
		kwl_timer_set(server, &home_launch_timer, server->home_launch_ms + HOME_LAUNCH_FORGET_MS + 1U);
		return;
	}

	/* Forgotten: its window is not waited for any more. */
	server->home_launching = 0;
}
