/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The script of the window's input (a diagnostic interface, on when the
 * environment has BROWSER_AUTOPILOT naming a file): from the first round of
 * the window's loop after ZBROWSER READY, the commands of the file are
 * carried out one after the other, so that the same input can be given to
 * the page again and again on a machine.  The commands are the ones of the
 * driver of the interact comparison:
 *
 *   settle MS | move T | down T [button] | up T [button] | click T | dblclick T | rclick T
 *   drag T1 T2 | wheel T DX DY | key NAME [shift] [ctrl] [alt] [meta] | type TEXT | tab [shift] | escape
 *   leave | shot NAME | load URL | wait-load MS | mark NAME | stats | interactive T MS | pad DY | quit
 *   ime-preedit [TEXT] | ime-commit TEXT | ime-state | open URL [close]
 *   window N | close | wait-window N MS
 *   wait-quiet MS LIMIT [#id] | wait-play LIMIT
 *   touch-down ID T | touch-move ID T | touch-up ID | touch-cancel
 *   fingers T DX DY | fingers-up
 *
 * A target T is "X,Y" (a place in the view's pixels), "#id" (the middle of
 * the element the page reported with a "@@RECT id x y w h" console line,
 * which counts the page's CSS pixels) or "#id@DX,DY" (DX,DY CSS pixels from
 * its top left corner); the places of an element are turned into the view's
 * pixels by the window's scale.  "pad DY" places the scroll
 * DY pixels further, as a finger does (browser_view_scroll_to, then
 * browser_view_set_overscroll 0: the pair the touch round places); it takes
 * no target.  The input is given to the
 * view with the calls the window's input is (browser_view_pointer_move and
 * the rest), in the view's own pixels.  The fingers' commands (ID is a
 * number naming the finger) are queued as the window queues the screen's
 * wl_touch events, so that the fingers' gestures, the scroller and the
 * decision who has the fingers (touch.c) carry them out as they carry the
 * screen's; a wait (settle) between them gives the time a finger takes.
 * "fingers" puts the pointer at T and scrolls a touch pad's two fingers there
 * by DX, DY pixels (right and down), and "fingers-up" lifts them; both are
 * queued as the window queues a touch pad's scrolling.
 * "key" gives the view its key directly; "escape" queues Esc in the window's
 * input as the keyboard's arrives, so that the shell's own shortcuts see it.
 * "ime-preedit" and "ime-commit" queue the input method's composed or committed
 * text (the rest of the line, as UTF-8) in the window's input, as the window
 * queues the screen's; the text composed has its cursor at its end, and no
 * text ends the composing.  "ime-state" writes "ZBROWSER AUTOPILOT ime target=N
 * caret=X,Y,W,H", what takes an input method's text now and where its caret is.
 * "open URL" queues the URL in the window's input as a later start of the
 * program hands it over (SHELL_EVENT_OPEN); with "close", the window is
 * closed too, before it takes the URL.
 *
 * Each command is written as "ZBROWSER AUTOPILOT >> <line>" before it runs.
 * A command that waits (settle, wait-load, interactive) does not hold the
 * window's thread: its round says how long until it looks again.  Other
 * lines: "ZBROWSER AUTOPILOT bad line=N" for a line that is no command,
 * "window N" makes the window of number N (the first is 0, the next opened
 * is 1, and so on) the one the commands that follow are for (the oldest
 * window while it is not open), "close" closes that window as the
 * compositor's close does, and "wait-window N MS" waits until the window of
 * number N is opened or MS have passed and writes "ZBROWSER AUTOPILOT window
 * N opened=1|0".
 * "wait-quiet MS LIMIT [#id]" waits until what the view shows has stood still
 * for MS, counted from the last load, press or key of a command at the
 * earliest (and, with an id, the page reported a rectangle for it since that
 * command and since the page became the one shown)
 * and "wait-play LIMIT" until the video of the page's player plays, both at
 * most LIMIT ms, and write "ZBROWSER AUTOPILOT wait-quiet state=quiet|timeout
 * t_ms=T" and "ZBROWSER AUTOPILOT wait-play state=play|timeout t_ms=T"; they
 * read what the engine finds only when the environment has BROWSER_WATCH.
 * "ZBROWSER AUTOPILOT norect #id" for a target without a rectangle (the
 * command is skipped), the answers of wait-load and interactive, and
 * "ZBROWSER AUTOPILOT done" at the end of the file (the window goes on).
 *
 * "shot NAME" writes the picture of the window's page as NAME.png in the
 * directory BROWSER_AUTOPILOT_SHOTS names, and the line "ZBROWSER AUTOPILOT
 * shot NAME width=W height=H from=window|page" ("shot NAME error=N" when it
 * could not).  from=window is the very frame the window shows (the CPU's
 * way); from=page is the page's latest committed frame drawn once more with
 * the CPU, since a frame the GPU drew is not read back: it does not show
 * what the GPU made of the page.  A video shown under the window is a hole
 * in either.  Without that directory nothing is written, and the line is
 * "ZBROWSER AUTOPILOT skip shot".
 */

#include "shell/internal.h"
#include "../stats-line.h"
#include "../../picture/png-write.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most rectangles the table keeps (one for each element of the page that has an id). */
#define AUTOPILOT_RECT_MAX	1024U

/* The longest id and the longest command line. */
#define AUTOPILOT_ID_MAX	64U
#define AUTOPILOT_LINE_MAX	1024U

/* The most words a command line is split into. */
#define AUTOPILOT_WORD_MAX	16U

/* How many moves a drag is made of between its press and its release. */
#define AUTOPILOT_DRAG_STEPS	10U

/* How long a click of "interactive" waits for its effect before it is made again, in microseconds. */
#define AUTOPILOT_CLICK_US	500000ULL

/* The longest a waiting step sleeps before it looks again, in milliseconds. */
#define AUTOPILOT_POLL_MS	50U

/*
 * How long wait-load waits, for a page that was loaded when it began, to
 * see whether a navigation starts (a click or a script that a command gave
 * just before it may start one a moment later), in microseconds.
 */
#define AUTOPILOT_GRACE_US	300000ULL

/* What the command being carried out waits for. */
enum autopilot_wait {
	AUTOPILOT_WAIT_NONE,
	AUTOPILOT_WAIT_SETTLE,
	AUTOPILOT_WAIT_LOAD,
	AUTOPILOT_WAIT_INTERACTIVE,
	AUTOPILOT_WAIT_WINDOW,
	AUTOPILOT_WAIT_QUIET,
	AUTOPILOT_WAIT_PLAY
};

/* How a load that wait-load waits for ended. */
enum autopilot_load {
	AUTOPILOT_LOAD_NONE,
	AUTOPILOT_LOAD_STOPPED,
	AUTOPILOT_LOAD_FAILED
};

/*
 * One rectangle the page reported for an element, in the page's CSS pixels
 * (the view's pixels are the window's scale of them).  A later report of the
 * same id replaces the earlier one, so the table holds the places of the
 * latest layout.  turn is the script's turn it was reported in.
 */
struct autopilot_rect {
	char id[AUTOPILOT_ID_MAX];
	double x;
	double y;
	double width;
	double height;
	unsigned turn;
};

/*
 * One named key: the words the DOM gives it and the text it types (empty
 * for a key with a name, as the window gives it; only the space key types).
 */
struct autopilot_key {
	const char *name;
	const char *key;
	const char *code;
	const char *text;
};

/*
 * The script being carried out: the file and the line it is at, what the
 * command under way waits for and until when, the answer of the load the
 * command waits for, the click of "interactive" (its place, how many were
 * made, when the next is due, and the navigation's start and the count of
 * the clicks that had an effect when it began), the number of the window the
 * commands are for (target), the window wait-window waits for and how many
 * windows the program has opened so far (opened), whether the target changed
 * and the loop is to look again (retarget), the pixels of the window in a CSS
 * pixel of the page (scale; the rectangles the page reported are in CSS
 * pixels), and the rectangles the page reported, with the turn (counted at
 * each load, press and key of a command and at each page that becomes the
 * one shown) that tells those reported since from the older ones.  shots is the directory of
 * the pictures (the environment's string, NULL for none) and shot the name of
 * the one asked of the loop.  read is the last reading of the view's counters, kept here
 * because it is large.
 *
 * It is the program's thread's (the load callback and the console callback
 * run on it, in browser_view_process), and lives from the start of the run
 * to its end.
 */
struct shell_autopilot {
	FILE *file;
	unsigned line_number;
	int done;
	int wait;
	uint64_t began_us;
	int64_t quiet_ms;
	char quiet_id[AUTOPILOT_ID_MAX];
	uint64_t deadline_us;
	int load;
	int committed;
	double pad_y;
	int pad_set;
	int64_t load_navigation;
	int load_was_done;
	float click_x;
	float click_y;
	unsigned clicks;
	uint64_t next_click_us;
	int64_t navigation_start_us;
	int64_t effect_count;
	unsigned target;
	unsigned wait_window;
	unsigned opened;
	int retarget;
	double scale;
	const char *shots;
	char shot[AUTOPILOT_ID_MAX];
	unsigned turn;
	unsigned rect_count;
	struct autopilot_rect rects[AUTOPILOT_RECT_MAX];
	struct browser_stats read;
};

/* The keys with a name, as the command file spells them. */
static const struct autopilot_key autopilot_keys[] = {
	{ "Enter", "Enter", "Enter", "" },
	{ "Tab", "Tab", "Tab", "" },
	{ "Escape", "Escape", "Escape", "" },
	{ "Backspace", "Backspace", "Backspace", "" },
	{ "Delete", "Delete", "Delete", "" },
	{ "ArrowUp", "ArrowUp", "ArrowUp", "" },
	{ "ArrowDown", "ArrowDown", "ArrowDown", "" },
	{ "ArrowLeft", "ArrowLeft", "ArrowLeft", "" },
	{ "ArrowRight", "ArrowRight", "ArrowRight", "" },
	{ "Home", "Home", "Home", "" },
	{ "End", "End", "End", "" },
	{ "PageUp", "PageUp", "PageUp", "" },
	{ "PageDown", "PageDown", "PageDown", "" },
	{ "Space", " ", "Space", " " },
	{ NULL, NULL, NULL, NULL }
};

static int autopilot_waiting(struct shell_autopilot *autopilot, struct browser_view *view, uint64_t now_us, int *next);
static int autopilot_wait_watched(struct shell_autopilot *autopilot, struct browser_view *view, uint64_t now_us, int *next);
static void autopilot_wait_interactive(struct shell_autopilot *autopilot, struct browser_view *view, uint64_t now_us, int *finished, int *next);
static const char *autopilot_load_state(struct shell_autopilot *autopilot, struct browser_view *view, uint64_t now_us);
static int autopilot_next(struct shell_autopilot *autopilot, struct shell_window *window, struct browser_view *view, uint64_t now_us, unsigned *requests);
static void autopilot_command(struct shell_autopilot *autopilot, struct shell_window *window, struct browser_view *view, char *line, uint64_t now_us, unsigned *requests);
static void autopilot_touch(struct shell_autopilot *autopilot, struct shell_window *window, char **words, unsigned count);
static void autopilot_touch_push(struct shell_window *window, unsigned type, int32_t id, float x, float y);
static void autopilot_escape(struct shell_window *window);
static void autopilot_open(struct shell_autopilot *autopilot, struct shell_window *window, const char *url);
static void autopilot_ime_text(struct shell_autopilot *autopilot, struct shell_window *window, int type, const char *text);
static void autopilot_ime_state(struct browser_view *view);
static void autopilot_pointer(struct shell_autopilot *autopilot, struct shell_window *window, struct browser_view *view, char **words, unsigned count);
static void autopilot_interactive(struct shell_autopilot *autopilot, struct browser_view *view, char **words, uint64_t now_us);
static void autopilot_mark(struct shell_autopilot *autopilot, struct browser_view *view, const char *name);
static void autopilot_key(struct browser_view *view, char **words, unsigned count, int *found);
static struct autopilot_rect *autopilot_find_rect(struct shell_autopilot *autopilot, const char *id);
static int autopilot_resolve(struct shell_autopilot *autopilot, const char *target, float *x, float *y);
static unsigned autopilot_split(char *line, char **words);
static int autopilot_button_of(const char *word);
static uint32_t autopilot_modifiers_of(char **words, unsigned first, unsigned count);
static void autopilot_code_of(char letter, char *code, size_t size);
static void autopilot_click(struct browser_view *view, float x, float y, int button);
static void autopilot_key_press(struct browser_view *view, const char *key, const char *code, const char *text, uint32_t modifiers);
static void autopilot_type(struct browser_view *view, const char *text);
static int autopilot_milliseconds(uint64_t microseconds);
static void autopilot_bad(struct shell_autopilot *autopilot);

/*
 * Opens the script the environment names (BROWSER_AUTOPILOT).  Reports 0
 * with *autopilot NULL when none is asked for, 0 with the script, ENOMEM,
 * or the error of opening the file (the caller says it).
 */
int
shell_autopilot_open(
	struct shell_autopilot **autopilot)
{
	struct shell_autopilot *made;
	const char *path;
	int error;

	/* Nothing runs unless asked for. */
	*autopilot = NULL;
	path = getenv("BROWSER_AUTOPILOT");
	if (path == NULL || path[0] == '\0')
		return 0;

	/* The script's state, which is large. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The command file. */
	made->file = fopen(path, "r");
	if (made->file == NULL) {
		error = errno;
		free(made);
		if (error == 0)
			error = EIO;
		return error;
	}

	/* The directory the pictures go to, when there is one. */
	made->shots = getenv("BROWSER_AUTOPILOT_SHOTS");
	if (made->shots != NULL && made->shots[0] == '\0')
		made->shots = NULL;

	/* Succeeded: the script runs from the next round. */
	*autopilot = made;
	return 0;
}

/*
 * Carries out the commands that are due, and reports how long until the
 * window's loop is to look again: the milliseconds a waiting command
 * leaves, 0 when the loop is to run again at once (the command asked
 * something of the loop, which *requests names), or -1 when the script
 * ended.
 */
int
shell_autopilot_round(
	struct shell_autopilot *autopilot,
	struct shell_window *window,
	struct browser_view *view,
	uint64_t now_us,
	unsigned opened,
	unsigned *requests)
{
	int finished;
	int next;
	int more;

	/* Nothing is asked of the loop yet, and how many windows were opened is known. */
	*requests = 0U;
	autopilot->opened = opened;

	/* The window's pixels in a CSS pixel now (the targets of elements are turned into the view's pixels). */
	autopilot->scale = 1.0;
	if (window->scale != 0U)
		autopilot->scale = (double)window->scale / (double)KL_SCALE_BASE;

	/* Carries out commands until one waits, asks something of the loop, or the file ends. */
	for (;;) {
		/* A script that ended has nothing to wait for. */
		if (autopilot->done)
			return -1;

		/* The command under way, which may wait. */
		if (autopilot->wait != AUTOPILOT_WAIT_NONE) {
			next = 0;
			finished = autopilot_waiting(autopilot, view, now_us, &next);
			if (!finished)
				return next;
			autopilot->wait = AUTOPILOT_WAIT_NONE;

			/* The window's loop runs once before the next command, so that the page's news (its console lines, which give the targets their places) is taken first. */
			return 0;
		}

		/* The next command. */
		more = autopilot_next(autopilot, window, view, now_us, requests);
		if (!more) {
			printf("ZBROWSER AUTOPILOT done\n");
			fflush(stdout);
			autopilot->done = 1;
			return -1;
		}

		/* A command that asks something of the loop, or changes the window it is for, is looked at before the next one runs. */
		if (*requests != 0U || autopilot->retarget) {
			autopilot->retarget = 0;
			return 0;
		}
	}
}

/* Returns the number of the window the commands are for. */
unsigned
shell_autopilot_target(
	const struct shell_autopilot *autopilot)
{
	return autopilot->target;
}

/*
 * Writes the picture the script asked the loop for (SHELL_AUTOPILOT_SHOT)
 * as a PNG file, and its line: width by height pixels of 0xAARRGGBB, packed
 * rows, with the word that says where they are from; or, with an error, the
 * line that says why there are none.
 */
void
shell_autopilot_shot(
	const struct shell_autopilot *autopilot,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	const char *from,
	int error)
{
	char path[AUTOPILOT_LINE_MAX];
	unsigned char *png;
	FILE *file;
	size_t size;
	size_t written;
	int length;
	int closed;

	/* The picture as a PNG in memory. */
	png = NULL;
	size = 0;
	if (error == 0)
		error = kl_picture_png(pixels, (int)width, (int)height, (size_t)width, &png, &size);

	/* The file, in the directory of the pictures. */
	file = NULL;
	if (error == 0) {
		length = snprintf(path, sizeof(path), "%s/%s.png", autopilot->shots, autopilot->shot);
		if (length < 0 || (size_t)length >= sizeof(path)) {
			error = ENAMETOOLONG;
		} else {
			file = fopen(path, "wb");
			if (file == NULL)
				error = errno;
		}
	}

	/* Its bytes; a write or a close that failed is told. */
	if (file != NULL) {
		written = fwrite(png, 1, size, file);
		closed = fclose(file);
		if (written != size || closed != 0)
			error = EIO;
	}
	free(png);

	/* The line. */
	if (error != 0)
		printf("ZBROWSER AUTOPILOT shot %s error=%d\n", autopilot->shot, error);
	else
		printf("ZBROWSER AUTOPILOT shot %s width=%u height=%u from=%s\n", autopilot->shot, (unsigned)width, (unsigned)height, from);
	fflush(stdout);
}

/*
 * Notes what became of a load the page's view told of, for the command that
 * waits for one (wait-load).
 */
void
shell_autopilot_load(
	struct shell_autopilot *autopilot,
	enum browser_load_state load)
{
	/* A load that stopped, failed or became a download ends the wait; one that started does not. */
	if (load == BROWSER_LOAD_STOPPED || load == BROWSER_LOAD_DOWNLOADED)
		autopilot->load = AUTOPILOT_LOAD_STOPPED;
	if (load == BROWSER_LOAD_FAILED)
		autopilot->load = AUTOPILOT_LOAD_FAILED;
}

/*
 * Notes that a page became the one shown (the view's committed callback),
 * for the command that waits for a load (wait-load).
 */
void
shell_autopilot_committed(
	struct shell_autopilot *autopilot)
{
	/* The page of the navigation under way is shown from now on. */
	autopilot->committed = 1;
	autopilot->pad_set = 0;
	autopilot->turn++;
}

/*
 * Keeps the rectangle a "@@RECT id x y w h" console line reports (a line
 * that is not one, does not parse or does not fit the table is ignored).
 */
void
shell_autopilot_rect(
	struct shell_autopilot *autopilot,
	const char *text,
	size_t length)
{
	char line[AUTOPILOT_LINE_MAX];
	char id[AUTOPILOT_ID_MAX];
	struct autopilot_rect *rect;
	double x;
	double y;
	double width;
	double height;
	int differs;
	int count;

	/* Only the lines the page's logger writes for the places. */
	if (length < 7U)
		return;
	differs = strncmp(text, "@@RECT ", 7U);
	if (differs != 0)
		return;

	/* Copies the text, which the callback does not end with a NUL. */
	if (length >= sizeof(line))
		return;
	memcpy(line, text, length);
	line[length] = '\0';

	/* Reads the id and the four numbers after the tag. */
	count = sscanf(line + 7, "%63s %lf %lf %lf %lf", id, &x, &y, &width, &height);
	if (count != 5)
		return;

	/* Finds the id's row, or takes the next free one. */
	rect = autopilot_find_rect(autopilot, id);
	if (rect == NULL) {
		if (autopilot->rect_count >= AUTOPILOT_RECT_MAX)
			return;
		rect = &autopilot->rects[autopilot->rect_count];
		autopilot->rect_count++;
		memcpy(rect->id, id, strlen(id) + 1U);
	}

	/* Stores the latest place of the element. */
	rect->x = x;
	rect->y = y;
	rect->width = width;
	rect->height = height;
	rect->turn = autopilot->turn;
}

/* Ends the script: the file and the state. */
void
shell_autopilot_close(
	struct shell_autopilot *autopilot)
{
	/* Never made. */
	if (autopilot == NULL)
		return;

	/* The file and the state. */
	if (autopilot->file != NULL)
		fclose(autopilot->file);
	free(autopilot);
}

/*
 * Looks at the command under way, which waits.  Reports 1 when it ended
 * (and said how), or 0 with *next the milliseconds to look again.
 */
static int
autopilot_waiting(
	struct shell_autopilot *autopilot,
	struct browser_view *view,
	uint64_t now_us,
	int *next)
{
	const char *state;
	uint64_t left;
	int finished;

	/* A wait for a time (settle): until the time comes. */
	if (autopilot->wait == AUTOPILOT_WAIT_SETTLE) {
		if (now_us >= autopilot->deadline_us)
			return 1;
		left = autopilot->deadline_us - now_us;
		*next = autopilot_milliseconds(left);
		return 0;
	}

	/* A wait for a window: until the program opened it, or the time passes. */
	if (autopilot->wait == AUTOPILOT_WAIT_WINDOW) {
		finished = autopilot->opened > autopilot->wait_window;
		if (!finished && now_us < autopilot->deadline_us) {
			left = autopilot->deadline_us - now_us;
			*next = autopilot_milliseconds(left);
			if (*next > (int)AUTOPILOT_POLL_MS)
				*next = (int)AUTOPILOT_POLL_MS;
			return 0;
		}
		printf("ZBROWSER AUTOPILOT window %u opened=%d\n", autopilot->wait_window, finished ? 1 : 0);
		fflush(stdout);
		return 1;
	}

	/* A wait for a load: until the page of the navigation under way has loaded, or the load failed, or the time passes. */
	if (autopilot->wait == AUTOPILOT_WAIT_LOAD) {
		state = autopilot_load_state(autopilot, view, now_us);
		if (state == NULL && now_us >= autopilot->deadline_us)
			state = "timeout";
		if (state != NULL) {
			printf("ZBROWSER AUTOPILOT wait-load state=%s t_ms=%llu\n", state, (unsigned long long)((now_us - autopilot->began_us) / 1000U));
			fflush(stdout);
			return 1;
		}
		left = autopilot->deadline_us - now_us;
		*next = autopilot_milliseconds(left);
		if (*next > (int)AUTOPILOT_POLL_MS)
			*next = (int)AUTOPILOT_POLL_MS;
		return 0;
	}

	/* A wait for the view to stand still, or for its video to play. */
	if (autopilot->wait == AUTOPILOT_WAIT_QUIET || autopilot->wait == AUTOPILOT_WAIT_PLAY) {
		finished = autopilot_wait_watched(autopilot, view, now_us, next);
		return finished;
	}

	/* A wait for a click's effect. */
	finished = 0;
	autopilot_wait_interactive(autopilot, view, now_us, &finished, next);
	return finished;
}

/*
 * Looks at a wait for the view to stand still or for its video to play.
 * Reports 1 when it ended (and said how), or 0 with *next the milliseconds
 * to look again.
 */
static int
autopilot_wait_watched(
	struct shell_autopilot *autopilot,
	struct browser_view *view,
	uint64_t now_us,
	int *next)
{
	const struct autopilot_rect *rect;
	const char *name;
	const char *state;
	int64_t value;
	uint64_t left;
	int error;
	int found;

	/* What the view tells now: -1 when it tells nothing. */
	value = -1;
	autopilot->read.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &autopilot->read);
	if (error == 0 && autopilot->wait == AUTOPILOT_WAIT_QUIET)
		value = stats_value(&autopilot->read, "watch.still.ms", -1);
	else if (error == 0)
		value = stats_value(&autopilot->read, "watch.play.ms", -1);

	/* Whether it came, or the time passed. */
	state = NULL;
	name = "wait-play";
	if (autopilot->wait == AUTOPILOT_WAIT_QUIET) {
		name = "wait-quiet";
		found = 1;
		if (autopilot->quiet_id[0] != '\0') {
			rect = autopilot_find_rect(autopilot, autopilot->quiet_id);
			found = rect != NULL && rect->turn == autopilot->turn;
		}
		if (value >= autopilot->quiet_ms && found)
			state = "quiet";
	} else if (value >= 0) {
		state = "play";
	}
	if (state == NULL && now_us >= autopilot->deadline_us)
		state = "timeout";

	/* It ended. */
	if (state != NULL) {
		printf("ZBROWSER AUTOPILOT %s state=%s t_ms=%llu\n", name, state, (unsigned long long)((now_us - autopilot->began_us) / 1000U));
		fflush(stdout);
		return 1;
	}

	/* Looks again soon. */
	left = autopilot->deadline_us - now_us;
	*next = autopilot_milliseconds(left);
	if (*next > (int)AUTOPILOT_POLL_MS)
		*next = (int)AUTOPILOT_POLL_MS;
	return 0;
}

/*
 * Tells how the load wait-load waits for stands: "failed" or "stopped" when
 * the view said so since the command began, "loaded" when the page of the
 * navigation under way has dispatched its load event, and NULL while it has
 * not.  A navigation that started after the command began is the one waited
 * for; when none did and the page had loaded already, the page counts as
 * loaded once a short time has passed without one starting.
 */
static const char *
autopilot_load_state(
	struct shell_autopilot *autopilot,
	struct browser_view *view,
	uint64_t now_us)
{
	const struct browser_stat *mark;
	int64_t navigation;
	int error;

	/* What the view told of the load since the command began. */
	if (autopilot->load == AUTOPILOT_LOAD_FAILED)
		return "failed";
	if (autopilot->load == AUTOPILOT_LOAD_STOPPED)
		return "stopped";

	/* The navigation under way and whether its load event came (marks of an earlier navigation are gone from a new one). */
	autopilot->read.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &autopilot->read);
	if (error != 0)
		return NULL;
	navigation = stats_value(&autopilot->read, "nav.count", 0);
	mark = stats_find(&autopilot->read, "mark.load.us");

	/* A page that became the one shown since the command began, and has dispatched its load event. */
	if (autopilot->committed && mark != NULL)
		return "loaded";

	/* A navigation that began after the command: its load event ends the wait. */
	if (navigation > autopilot->load_navigation) {
		if (mark != NULL)
			return "loaded";
		return NULL;
	}

	/* The navigation under way when the command began, still loading: its load event ends the wait. */
	if (!autopilot->load_was_done) {
		if (mark != NULL)
			return "loaded";
		return NULL;
	}

	/* A page that had loaded, and no navigation started in the grace time: nothing is loading. */
	if (now_us - autopilot->began_us >= AUTOPILOT_GRACE_US)
		return "loaded";

	/* Not yet known whether one starts. */
	return NULL;
}

/*
 * Looks at the click "interactive" waits for the effect of: the effect
 * ends the command, a time that passed ends it too, and a click that went
 * without an effect for half a second is made again.  Sets *finished when
 * it ended, and *next as the milliseconds to look again.
 */
static void
autopilot_wait_interactive(
	struct shell_autopilot *autopilot,
	struct browser_view *view,
	uint64_t now_us,
	int *finished,
	int *next)
{
	uint64_t until;
	int64_t effects;
	int64_t last;
	int error;

	/* The view's counters now. */
	autopilot->read.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &autopilot->read);
	effects = 0;
	if (error == 0)
		effects = stats_value(&autopilot->read, "input.effect.count", 0);

	/* A click that changed the page: the time from the navigation's start to the click's effect. */
	if (error == 0 && effects > autopilot->effect_count) {
		last = stats_value(&autopilot->read, "input.effect.last.us", autopilot->navigation_start_us);
		stats_mark_line(stdout, stats_value(&autopilot->read, "nav.count", 0), "interactive", last - autopilot->navigation_start_us);
		printf("ZBROWSER AUTOPILOT interactive clicks=%u\n", autopilot->clicks);
		fflush(stdout);
		*finished = 1;
		return;
	}

	/* The time passed without one. */
	if (now_us >= autopilot->deadline_us) {
		printf("ZBROWSER AUTOPILOT interactive timeout clicks=%u\n", autopilot->clicks);
		fflush(stdout);
		*finished = 1;
		return;
	}

	/* A click that had no effect for a while is made again. */
	if (now_us >= autopilot->next_click_us) {
		autopilot->turn++;
		autopilot_click(view, autopilot->click_x, autopilot->click_y, BROWSER_BUTTON_PRIMARY);
		autopilot->clicks++;
		autopilot->next_click_us = now_us + AUTOPILOT_CLICK_US;
	}

	/* Looks again soon, but not past the next click or the end. */
	until = autopilot->next_click_us;
	if (autopilot->deadline_us < until)
		until = autopilot->deadline_us;
	*next = autopilot_milliseconds(until - now_us);
	if (*next > (int)AUTOPILOT_POLL_MS)
		*next = (int)AUTOPILOT_POLL_MS;
	*finished = 0;
}

/*
 * Reads the next command of the file and carries it out.  Returns 1 when a
 * command was carried out (or skipped), and 0 at the end of the file.
 */
static int
autopilot_next(
	struct shell_autopilot *autopilot,
	struct shell_window *window,
	struct browser_view *view,
	uint64_t now_us,
	unsigned *requests)
{
	char line[AUTOPILOT_LINE_MAX];
	char *text;

	/* Takes lines until one is a command. */
	for (;;) {
		text = fgets(line, (int)sizeof(line), autopilot->file);
		if (text == NULL)
			return 0;
		autopilot->line_number++;
		line[strcspn(line, "\r\n")] = '\0';

		/* Skips an empty line and a comment. */
		if (line[0] == '\0' || line[0] == '#')
			continue;

		/* Writes the line, then carries it out. */
		printf("ZBROWSER AUTOPILOT >> %s\n", line);
		fflush(stdout);
		autopilot_command(autopilot, window, view, line, now_us, requests);
		return 1;
	}
}

/*
 * Carries out one command line, cut into words in place.  A command that
 * waits sets what it waits for; one that asks something of the window's loop
 * sets the bit of it in *requests.
 */
static void
autopilot_command(
	struct shell_autopilot *autopilot,
	struct shell_window *window,
	struct browser_view *view,
	char *line,
	uint64_t now_us,
	unsigned *requests)
{
	char copy[AUTOPILOT_LINE_MAX];
	char *words[AUTOPILOT_WORD_MAX];
	const char *text;
	size_t length;
	unsigned count;
	uint32_t modifiers;
	int found;
	double largest_x;
	double largest_y;
	float x;
	float y;
	int error;
	int differs;

	/* Keeps the whole line for the commands that take the rest of it (type). */
	memcpy(copy, line, strlen(line) + 1U);

	/* Cuts the line into words. */
	count = autopilot_split(line, words);
	if (count == 0U)
		return;
	differs = strcmp(words[0], "settle");

	/* Waits for a time. */
	if (differs == 0 && count == 2U) {
		autopilot->wait = AUTOPILOT_WAIT_SETTLE;
		autopilot->deadline_us = now_us + (uint64_t)(atof(words[1]) * 1000.0);
		return;
	}

	/* Types the rest of the line, which may hold spaces. */
	differs = strcmp(words[0], "type");
	if (differs == 0) {
		text = copy + 4;
		if (*text == ' ')
			text++;
		autopilot->turn++;
		autopilot_type(view, text);
		return;
	}

	/* Takes the pointer out of the view. */
	differs = strcmp(words[0], "leave");
	if (differs == 0) {
		browser_view_pointer_leave(view);
		return;
	}

	/* Asks the window's loop for a picture, when there is a directory for it. */
	differs = strcmp(words[0], "shot");
	if (differs == 0 && count == 2U) {
		if (autopilot->shots == NULL) {
			printf("ZBROWSER AUTOPILOT skip shot\n");
			fflush(stdout);
			return;
		}
		snprintf(autopilot->shot, sizeof(autopilot->shot), "%s", words[1]);
		*requests |= SHELL_AUTOPILOT_SHOT;
		return;
	}

	/* Presses a key, a named one or a printable character. */
	differs = strcmp(words[0], "key");
	if (differs == 0 && count >= 2U) {
		found = 0;
		autopilot_key(view, words, count, &found);
		if (found)
			autopilot->turn++;
		else
			autopilot_bad(autopilot);
		return;
	}

	/* Composes the rest of the line in the input method's preedit, which the loop takes before the next command. */
	differs = strcmp(words[0], "ime-preedit");
	if (differs == 0) {
		text = copy + 11;
		if (*text == ' ')
			text++;
		autopilot->turn++;
		autopilot_ime_text(autopilot, window, SHELL_EVENT_TEXT_PREEDIT, text);
		return;
	}

	/* Commits the rest of the line as the input method's text, which the loop takes before the next command. */
	differs = strcmp(words[0], "ime-commit");
	if (differs == 0 && count >= 2U) {
		text = copy + 10;
		if (*text == ' ')
			text++;
		autopilot->turn++;
		autopilot_ime_text(autopilot, window, SHELL_EVENT_TEXT_COMMIT, text);
		return;
	}

	/* Hands the window a URL as a later start of the program does, which the loop takes before the next command. */
	differs = strcmp(words[0], "open");
	if (differs == 0 && count == 2U) {
		autopilot->turn++;
		autopilot_open(autopilot, window, words[1]);
		return;
	}

	/* With "close", the window closes too, which the loop does before it takes the URL. */
	if (differs == 0 && count == 3U) {
		differs = strcmp(words[2], "close");
		if (differs == 0) {
			autopilot->turn++;
			autopilot_open(autopilot, window, words[1]);
			*requests |= SHELL_AUTOPILOT_CLOSE;
			return;
		}
	}

	/* Writes what takes an input method's text and where its caret is. */
	differs = strcmp(words[0], "ime-state");
	if (differs == 0 && count == 1U) {
		autopilot_ime_state(view);
		return;
	}

	/* Presses and lets go of Esc through the window's own input, which the loop takes before the next command. */
	differs = strcmp(words[0], "escape");
	if (differs == 0 && count == 1U) {
		autopilot_escape(window);
		autopilot->retarget = 1;
		return;
	}

	/* Moves to the next field in the focus order. */
	differs = strcmp(words[0], "tab");
	if (differs == 0) {
		modifiers = autopilot_modifiers_of(words, 1U, count);
		autopilot->turn++;
		autopilot_key_press(view, "Tab", "Tab", "", modifiers);
		return;
	}

	/* Asks the view to load another page. */
	differs = strcmp(words[0], "load");
	if (differs == 0 && count == 2U) {
		autopilot->turn++;
		error = browser_view_load(view, words[1]);
		if (error != 0) {
			printf("ZBROWSER ERROR autopilot load error=%d\n", error);
			fflush(stdout);
		}
		return;
	}

	/* Waits for the load that is under way to stop or fail. */
	differs = strcmp(words[0], "wait-load");
	if (differs == 0 && count == 2U) {
		autopilot->wait = AUTOPILOT_WAIT_LOAD;
		autopilot->load = AUTOPILOT_LOAD_NONE;
		autopilot->committed = 0;
		autopilot->began_us = now_us;
		autopilot->load_navigation = 0;
		autopilot->load_was_done = 0;
		autopilot->read.version = BROWSER_STATS_VERSION;
		error = browser_view_stats(view, &autopilot->read);
		if (error == 0) {
			autopilot->load_navigation = stats_value(&autopilot->read, "nav.count", 0);
			if (stats_find(&autopilot->read, "mark.load.us") != NULL)
				autopilot->load_was_done = 1;
		}
		autopilot->deadline_us = now_us + (uint64_t)(atof(words[1]) * 1000.0);
		return;
	}

	/* Waits for the view to stand still. */
	differs = strcmp(words[0], "wait-quiet");
	if (differs == 0 && (count == 3U || count == 4U)) {
		autopilot->quiet_id[0] = '\0';
		if (count == 4U) {
			/* The id, which must be one. */
			length = strlen(words[3]);
			if (words[3][0] != '#' || length < 2U || length > AUTOPILOT_ID_MAX) {
				autopilot_bad(autopilot);
				return;
			}
			memcpy(autopilot->quiet_id, words[3] + 1, length);
		}
		autopilot->wait = AUTOPILOT_WAIT_QUIET;
		autopilot->quiet_ms = atoi(words[1]);
		autopilot->began_us = now_us;
		autopilot->deadline_us = now_us + (uint64_t)(atof(words[2]) * 1000.0);
		return;
	}

	/* Waits for the view's video to play. */
	differs = strcmp(words[0], "wait-play");
	if (differs == 0 && count == 2U) {
		autopilot->wait = AUTOPILOT_WAIT_PLAY;
		autopilot->began_us = now_us;
		autopilot->deadline_us = now_us + (uint64_t)(atof(words[1]) * 1000.0);
		return;
	}

	/* Writes the MARK line of the moment. */
	differs = strcmp(words[0], "mark");
	if (differs == 0 && count == 2U) {
		autopilot_mark(autopilot, view, words[1]);
		return;
	}

	/* Asks the window's loop for a STATS line now. */
	differs = strcmp(words[0], "stats");
	if (differs == 0 && count == 1U) {
		*requests |= SHELL_AUTOPILOT_STATS;
		return;
	}

	/* Clicks until the page has changed. */
	differs = strcmp(words[0], "interactive");
	if (differs == 0 && count == 3U) {
		autopilot_interactive(autopilot, view, words, now_us);
		return;
	}

	/* Makes another window the one the commands are for. */
	differs = strcmp(words[0], "window");
	if (differs == 0 && count == 2U) {
		autopilot->target = (unsigned)strtoul(words[1], NULL, 10);
		autopilot->retarget = 1;
		return;
	}

	/* Asks the loop to close the window the commands are for. */
	differs = strcmp(words[0], "close");
	if (differs == 0 && count == 1U) {
		*requests |= SHELL_AUTOPILOT_CLOSE;
		return;
	}

	/* Waits for the program to open a window. */
	differs = strcmp(words[0], "wait-window");
	if (differs == 0 && count == 3U) {
		autopilot->wait = AUTOPILOT_WAIT_WINDOW;
		autopilot->wait_window = (unsigned)strtoul(words[1], NULL, 10);
		autopilot->deadline_us = now_us + (uint64_t)(atof(words[2]) * 1000.0);
		return;
	}

	/* Asks the loop to end the program. */
	differs = strcmp(words[0], "quit");
	if (differs == 0 && count == 1U) {
		*requests |= SHELL_AUTOPILOT_QUIT;
		return;
	}

	/* Places the scroll further, as a finger does: from the page's scroll the first time, within its range. */
	differs = strcmp(words[0], "pad");
	if (differs == 0 && count == 2U) {
		if (!autopilot->pad_set) {
			autopilot->pad_y = browser_view_scroll_y(view);
			autopilot->pad_set = 1;
		}
		error = browser_view_scroll_range(view, &largest_x, &largest_y);
		if (error != 0)
			largest_y = 0.0;
		autopilot->pad_y += atof(words[1]);
		if (autopilot->pad_y > largest_y)
			autopilot->pad_y = largest_y;
		if (autopilot->pad_y < 0.0)
			autopilot->pad_y = 0.0;
		(void)browser_view_scroll_to(view, 0.0, autopilot->pad_y);
		(void)browser_view_set_overscroll(view, 0.0, 0.0);
		return;
	}

	/* The fingers' commands go through the window's touch queue. */
	if (strncmp(words[0], "touch-", 6) == 0) {
		autopilot_touch(autopilot, window, words, count);
		return;
	}

	/* A touch pad's two fingers scroll at a place, or lift. */
	differs = strcmp(words[0], "fingers-up");
	if (differs == 0 && count == 1U) {
		autopilot_touch_push(window, SHELL_TOUCH_PAD_STOP, -1, 0.0f, 0.0f);
		return;
	}
	differs = strcmp(words[0], "fingers");
	if (differs == 0 && count == 4U) {
		error = autopilot_resolve(autopilot, words[1], &x, &y);
		if (error != 0) {
			printf("ZBROWSER AUTOPILOT norect %s\n", words[1]);
			fflush(stdout);
			return;
		}
		window->pointer_x = (int)x;
		window->pointer_y = (int)y;
		autopilot_touch_push(window, SHELL_TOUCH_PAD, -1, (float)atof(words[2]), (float)atof(words[3]));
		return;
	}

	/* The rest of the commands have a target. */
	autopilot_pointer(autopilot, window, view, words, count);
}

/*
 * Carries out a finger's command: touch-down ID T and touch-move ID T put
 * the finger ID at the target, touch-up ID lifts it, touch-cancel takes
 * every finger away.  Queued as the window queues the screen's touches,
 * with the clock's time as their arrival and compositor time.
 */
static void
autopilot_touch(
	struct shell_autopilot *autopilot,
	struct shell_window *window,
	char **words,
	unsigned count)
{
	float x;
	float y;
	int error;
	int32_t id;

	/* Every finger taken away. */
	if (strcmp(words[0], "touch-cancel") == 0 && count == 1U) {
		autopilot_touch_push(window, SHELL_TOUCH_CANCEL, -1, 0.0f, 0.0f);
		return;
	}

	/* A finger lifted. */
	if (strcmp(words[0], "touch-up") == 0 && count == 2U) {
		autopilot_touch_push(window, SHELL_TOUCH_UP, (int32_t)strtol(words[1], NULL, 10), 0.0f, 0.0f);
		return;
	}

	/* A finger put at a place: down, or moved. */
	if ((strcmp(words[0], "touch-down") == 0 || strcmp(words[0], "touch-move") == 0) && count == 3U) {
		id = (int32_t)strtol(words[1], NULL, 10);
		error = autopilot_resolve(autopilot, words[2], &x, &y);
		if (error != 0) {
			printf("ZBROWSER AUTOPILOT norect %s\n", words[2]);
			fflush(stdout);
			return;
		}
		if (strcmp(words[0], "touch-down") == 0)
			autopilot_touch_push(window, SHELL_TOUCH_DOWN, id, x, y);
		else
			autopilot_touch_push(window, SHELL_TOUCH_MOTION, id, x, y);
		return;
	}

	/* Anything else is no command. */
	autopilot_bad(autopilot);
}

/* Queues Esc pressed and let go in the window's queue of inputs (a full queue drops them, as the window's). */
static void
autopilot_escape(
	struct shell_window *window)
{
	struct shell_event *event;
	unsigned slot;
	int pressed;

	/* The press, then the release. */
	for (pressed = 1; pressed >= 0; pressed--) {
		if (window->event_count == SHELL_WINDOW_EVENTS)
			return;
		slot = (window->event_first + window->event_count) % SHELL_WINDOW_EVENTS;
		window->event_count++;
		event = &window->events[slot];
		memset(event, 0, sizeof(*event));
		event->type = SHELL_EVENT_KEY;
		event->key = SHELL_KEY_ESCAPE;
		event->pressed = pressed;
		event->modifiers = window->modifiers;
	}
}

/*
 * Queues an input method's composed or committed text in the window's queue of
 * inputs, as the window queues the screen's (a full queue drops it); a text
 * too long for an input is no command.
 */
static void
autopilot_ime_text(
	struct shell_autopilot *autopilot,
	struct shell_window *window,
	int type,
	const char *text)
{
	struct shell_event *event;
	size_t length;
	unsigned slot;

	/* A text that does not fit an input is refused. */
	length = strlen(text);
	if (length >= sizeof(window->events[0].text)) {
		autopilot_bad(autopilot);
		return;
	}

	/* A full queue drops the input. */
	if (window->event_count == SHELL_WINDOW_EVENTS)
		return;

	/* The input, after the ones before it, with the cursor of a composed text at its end. */
	slot = (window->event_first + window->event_count) % SHELL_WINDOW_EVENTS;
	window->event_count++;
	event = &window->events[slot];
	memset(event, 0, sizeof(*event));
	event->type = type;
	event->modifiers = window->modifiers;
	memcpy(event->text, text, length);
	if (type == SHELL_EVENT_TEXT_PREEDIT) {
		event->begin = (int32_t)length;
		event->end = (int32_t)length;
	}

	/* The loop takes it before the next command. */
	autopilot->retarget = 1;
}

/*
 * Queues a URL in the window's queue of inputs, as a later start of the
 * program's list is queued (the window frees it; a full queue drops it).
 */
static void
autopilot_open(
	struct shell_autopilot *autopilot,
	struct shell_window *window,
	const char *url)
{
	struct shell_event *event;
	char *data;
	unsigned slot;

	/* A full queue drops the input. */
	if (window->event_count == SHELL_WINDOW_EVENTS)
		return;

	/* The list of one URL, which the one who takes the event frees. */
	data = strdup(url);
	if (data == NULL)
		return;

	/* The input, after the ones before it. */
	slot = (window->event_first + window->event_count) % SHELL_WINDOW_EVENTS;
	window->event_count++;
	event = &window->events[slot];
	memset(event, 0, sizeof(*event));
	event->type = SHELL_EVENT_OPEN;
	event->modifiers = window->modifiers;
	event->data = data;

	/* The loop takes it before the next command. */
	autopilot->retarget = 1;
}

/* Writes what takes an input method's text now and where its caret is (none: target=0). */
static void
autopilot_ime_state(
	struct browser_view *view)
{
	float caret[4];
	int target;

	/* What the shell asks of the view for its text input. */
	target = browser_view_text_target(view, caret);
	printf("ZBROWSER AUTOPILOT ime target=%d caret=%.0f,%.0f,%.0f,%.0f\n", target, caret[0], caret[1], caret[2], caret[3]);
	fflush(stdout);
}

/* Queues one touch input of a finger in the window's queue (a full queue drops it, as the window's). */
static void
autopilot_touch_push(
	struct shell_window *window,
	unsigned type,
	int32_t id,
	float x,
	float y)
{
	struct shell_touch_event *event;
	uint64_t arrival;

	/* A full queue drops the input. */
	if (window->touch_count >= SHELL_WINDOW_TOUCHES)
		return;

	/* The input, after the ones before it; the compositor's time is the arrival's milliseconds. */
	arrival = shell_touch_clock();
	event = &window->touches[window->touch_count];
	window->touch_count++;
	memset(event, 0, sizeof(*event));
	event->type = type;
	event->id = id;
	event->x = x;
	event->y = y;
	event->time = (uint32_t)(arrival / 1000U);
	event->arrival = arrival;
	if (type == SHELL_TOUCH_CANCEL)
		event->time = 0U;
}

/*
 * Carries out a command with a target: the pointer's moves, buttons and
 * wheel.  A target without a rectangle is written as "norect" and the
 * command is skipped; a line that is no command is written as "bad".
 */
static void
autopilot_pointer(
	struct shell_autopilot *autopilot,
	struct shell_window *window,
	struct browser_view *view,
	char **words,
	unsigned count)
{
	static const char *const names[] = {
		"move", "down", "up", "click", "dblclick", "rclick", "drag", "wheel", NULL
	};
	float x;
	float y;
	float to_x;
	float to_y;
	unsigned step;
	unsigned index;
	int pressing;
	int letting_go;
	int button;
	int error;
	int differs;

	/* A command with a target has at least the target, and is one of the pointer's. */
	if (count < 2U) {
		autopilot_bad(autopilot);
		return;
	}
	for (index = 0U;
	     names[index] != NULL;
	     index++) {
		differs = strcmp(words[0], names[index]);
		if (differs == 0)
			break;
	}
	if (names[index] == NULL) {
		autopilot_bad(autopilot);
		return;
	}

	/* The place of the target; a command without one is skipped. */
	error = autopilot_resolve(autopilot, words[1], &x, &y);
	if (error != 0) {
		printf("ZBROWSER AUTOPILOT norect %s\n", words[1]);
		fflush(stdout);
		return;
	}

	/* Moves the pointer. */
	differs = strcmp(words[0], "move");
	if (differs == 0) {
		browser_view_pointer_move(view, x, y, 0);
		return;
	}

	/* Presses or lets go of a button (the left one unless a word names another). */
	pressing = strcmp(words[0], "down");
	letting_go = strcmp(words[0], "up");
	if (pressing == 0 || letting_go == 0) {
		button = BROWSER_BUTTON_PRIMARY;
		if (count >= 3U)
			button = autopilot_button_of(words[2]);
		if (button < 0) {
			autopilot_bad(autopilot);
			return;
		}
		if (pressing == 0)
			autopilot->turn++;
		browser_view_pointer_move(view, x, y, 0);
		browser_view_pointer_button(view, x, y, button, pressing == 0, 0);
		return;
	}

	/* A click of the left button. */
	differs = strcmp(words[0], "click");
	if (differs == 0) {
		autopilot->turn++;
		autopilot_click(view, x, y, BROWSER_BUTTON_PRIMARY);
		return;
	}

	/* Two clicks of the left button. */
	differs = strcmp(words[0], "dblclick");
	if (differs == 0) {
		autopilot->turn++;
		autopilot_click(view, x, y, BROWSER_BUTTON_PRIMARY);
		autopilot_click(view, x, y, BROWSER_BUTTON_PRIMARY);
		return;
	}

	/* A click of the right button. */
	differs = strcmp(words[0], "rclick");
	if (differs == 0) {
		autopilot->turn++;
		autopilot_click(view, x, y, BROWSER_BUTTON_SECONDARY);
		return;
	}

	/* Presses at the first place, moves in steps, and lets go at the second. */
	differs = strcmp(words[0], "drag");
	if (differs == 0 && count >= 3U) {
		error = autopilot_resolve(autopilot, words[2], &to_x, &to_y);
		if (error != 0) {
			printf("ZBROWSER AUTOPILOT norect %s\n", words[2]);
			fflush(stdout);
			return;
		}
		autopilot->turn++;
		browser_view_pointer_move(view, x, y, 0);
		browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0);
		for (step = 1U;
		     step <= AUTOPILOT_DRAG_STEPS;
		     step++) {
			browser_view_pointer_move(view,
						  x + (to_x - x) * (float)step / (float)AUTOPILOT_DRAG_STEPS,
						  y + (to_y - y) * (float)step / (float)AUTOPILOT_DRAG_STEPS,
						  0);
		}
		browser_view_pointer_button(view, to_x, to_y, BROWSER_BUTTON_PRIMARY, 0, 0);
		return;
	}

	/* Turns the wheel at the place, as the window's input (the way a person's wheel goes). */
	differs = strcmp(words[0], "wheel");
	if (differs == 0 && count >= 4U) {
		shell_window_wheel(window, (int)x, (int)y, (int)atof(words[2]), (int)atof(words[3]));
		return;
	}

	/* Anything else is no command. */
	autopilot_bad(autopilot);
}

/*
 * Starts "interactive T MS": reads the navigation's start and how many
 * clicks had an effect so far, makes the first click, and waits for the
 * count to grow for MS milliseconds, clicking again every half second.
 */
static void
autopilot_interactive(
	struct shell_autopilot *autopilot,
	struct browser_view *view,
	char **words,
	uint64_t now_us)
{
	float x;
	float y;
	int error;

	/* The place of the target; a command without one is skipped. */
	error = autopilot_resolve(autopilot, words[1], &x, &y);
	if (error != 0) {
		printf("ZBROWSER AUTOPILOT norect %s\n", words[1]);
		fflush(stdout);
		return;
	}

	/* What the counters were before the first click. */
	autopilot->read.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &autopilot->read);
	autopilot->navigation_start_us = 0;
	autopilot->effect_count = 0;
	if (error == 0) {
		autopilot->navigation_start_us = stats_value(&autopilot->read, "nav.start.us", 0);
		autopilot->effect_count = stats_value(&autopilot->read, "input.effect.count", 0);
	}

	/* The first click, and when the next is due. */
	autopilot->click_x = x;
	autopilot->click_y = y;
	autopilot->turn++;
	autopilot_click(view, x, y, BROWSER_BUTTON_PRIMARY);
	autopilot->clicks = 1U;
	autopilot->next_click_us = now_us + AUTOPILOT_CLICK_US;

	/* The wait for the effect, until the time given. */
	autopilot->wait = AUTOPILOT_WAIT_INTERACTIVE;
	autopilot->deadline_us = now_us + (uint64_t)(atof(words[2]) * 1000.0);
}

/* Writes the MARK line of a name at the moment: the time since the navigation started. */
static void
autopilot_mark(
	struct shell_autopilot *autopilot,
	struct browser_view *view,
	const char *name)
{
	int64_t navigation;
	int64_t start;
	int64_t now;
	int error;

	/* The view's counters now. */
	autopilot->read.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &autopilot->read);
	if (error != 0)
		return;

	/* The navigation, and how long it has been going on by the engine's clock. */
	navigation = stats_value(&autopilot->read, "nav.count", 0);
	start = stats_value(&autopilot->read, "nav.start.us", 0);
	now = stats_value(&autopilot->read, "clock.now.us", 0);

	/* The line. */
	stats_mark_line(stdout, navigation, name, now - start);
}

/*
 * Presses and lets go of the key of a "key" command: a named one, or a
 * printable character.  Sets *found when the key is one of them.
 */
static void
autopilot_key(
	struct browser_view *view,
	char **words,
	unsigned count,
	int *found)
{
	char code[16];
	const struct autopilot_key *entry;
	uint32_t modifiers;
	size_t length;
	int differs;

	/* The modifiers the words after the key name. */
	modifiers = autopilot_modifiers_of(words, 2U, count);

	/* A key with a name. */
	for (entry = autopilot_keys;
	     entry->name != NULL;
	     entry++) {
		differs = strcmp(entry->name, words[1]);
		if (differs == 0) {
			autopilot_key_press(view, entry->key, entry->code, entry->text, modifiers);
			*found = 1;
			return;
		}
	}

	/* A printable character. */
	length = strlen(words[1]);
	if (length == 1U) {
		autopilot_code_of(words[1][0], code, sizeof(code));
		autopilot_key_press(view, words[1], code, words[1], modifiers);
		*found = 1;
	}
}

/*
 * Finds the rectangle of an element by its id, or NULL when the page has
 * not reported the id.
 */
static struct autopilot_rect *
autopilot_find_rect(
	struct shell_autopilot *autopilot,
	const char *id)
{
	unsigned index;
	int differs;

	/* Looks at each row. */
	for (index = 0U;
	     index < autopilot->rect_count;
	     index++) {
		differs = strcmp(autopilot->rects[index].id, id);
		if (differs == 0)
			return &autopilot->rects[index];
	}

	/* The page has not reported the id. */
	return NULL;
}

/*
 * Turns a target of a command into a place in the view (its pixels): "#id" is
 * the middle of the element's rectangle, "#id@DX,DY" is DX,DY from its top
 * left corner (the rectangle and the offset are in the page's CSS pixels,
 * which are the window's scale of the view's pixels), and "X,Y" is a place in
 * the view's pixels as it is.  Returns 0 with the place, or 1
 * when the target is not of these forms or the id has no rectangle.
 */
static int
autopilot_resolve(
	struct shell_autopilot *autopilot,
	const char *target,
	float *x,
	float *y)
{
	char id[AUTOPILOT_ID_MAX];
	const char *at;
	struct autopilot_rect *rect;
	size_t length;
	double offset_x;
	double offset_y;
	int count;

	/* Takes a place in the view as it is. */
	if (target[0] != '#') {
		count = sscanf(target, "%f,%f", x, y);
		if (count != 2)
			return 1;
		return 0;
	}

	/* Cuts the id from an offset that follows it. */
	at = strchr(target, '@');
	if (at != NULL)
		length = (size_t)(at - target) - 1U;
	else
		length = strlen(target) - 1U;
	if (length == 0U || length >= sizeof(id))
		return 1;
	memcpy(id, target + 1, length);
	id[length] = '\0';

	/* Finds the element's rectangle. */
	rect = autopilot_find_rect(autopilot, id);
	if (rect == NULL)
		return 1;

	/* The middle of the element. */
	if (at == NULL) {
		*x = (float)((rect->x + rect->width / 2.0) * autopilot->scale);
		*y = (float)((rect->y + rect->height / 2.0) * autopilot->scale);
		return 0;
	}

	/* The place the offset gives from the element's top left corner. */
	count = sscanf(at + 1, "%lf,%lf", &offset_x, &offset_y);
	if (count != 2)
		return 1;
	*x = (float)((rect->x + offset_x) * autopilot->scale);
	*y = (float)((rect->y + offset_y) * autopilot->scale);

	/* Succeeded: the place of the target. */
	return 0;
}

/* Cuts a command line into words at its spaces, in place; returns the number of words, at most AUTOPILOT_WORD_MAX. */
static unsigned
autopilot_split(
	char *line,
	char **words)
{
	unsigned count;
	char *cursor;

	count = 0U;
	cursor = line;

	/* Takes each run of non-space characters as a word. */
	while (*cursor != '\0' && count < AUTOPILOT_WORD_MAX) {
		while (*cursor == ' ' || *cursor == '\t')
			cursor++;
		if (*cursor == '\0')
			break;
		words[count] = cursor;
		count++;
		while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t')
			cursor++;
		if (*cursor != '\0') {
			*cursor = '\0';
			cursor++;
		}
	}

	/* How many words the line has. */
	return count;
}

/* Names the view's button of a button word of the command file; -1 for a word that is no button. */
static int
autopilot_button_of(
	const char *word)
{
	int differs;

	/* Chooses by the word. */
	differs = strcmp(word, "left");
	if (differs == 0)
		return BROWSER_BUTTON_PRIMARY;
	differs = strcmp(word, "middle");
	if (differs == 0)
		return BROWSER_BUTTON_MIDDLE;
	differs = strcmp(word, "right");
	if (differs == 0)
		return BROWSER_BUTTON_SECONDARY;

	/* A word that is no button. */
	return -1;
}

/* Gathers the modifier keys the words from first on name (BROWSER_MOD_* bits); a word that names none is ignored. */
static uint32_t
autopilot_modifiers_of(
	char **words,
	unsigned first,
	unsigned count)
{
	unsigned index;
	uint32_t modifiers;
	int differs;

	modifiers = 0U;

	/* Adds the bit of each word that names a modifier. */
	for (index = first;
	     index < count;
	     index++) {
		differs = strcmp(words[index], "shift");
		if (differs == 0) {
			modifiers |= BROWSER_MOD_SHIFT;
			continue;
		}
		differs = strcmp(words[index], "ctrl");
		if (differs == 0) {
			modifiers |= BROWSER_MOD_CTRL;
			continue;
		}
		differs = strcmp(words[index], "alt");
		if (differs == 0) {
			modifiers |= BROWSER_MOD_ALT;
			continue;
		}
		differs = strcmp(words[index], "meta");
		if (differs == 0)
			modifiers |= BROWSER_MOD_META;
	}

	/* The modifiers that were named. */
	return modifiers;
}

/* Writes the DOM code of a printable character: KeyX for a letter, DigitN for a digit, Space for the space, and Unidentified for the rest. */
static void
autopilot_code_of(
	char letter,
	char *code,
	size_t size)
{
	int alphabetic;
	int digit;

	/* Chooses by the kind of the character. */
	alphabetic = isalpha((unsigned char)letter);
	digit = isdigit((unsigned char)letter);
	if (alphabetic != 0)
		snprintf(code, size, "Key%c", toupper((unsigned char)letter));
	else if (digit != 0)
		snprintf(code, size, "Digit%c", letter);
	else if (letter == ' ')
		snprintf(code, size, "Space");
	else
		snprintf(code, size, "Unidentified");
}

/* Moves the pointer to a place, presses a button there and lets it go. */
static void
autopilot_click(
	struct browser_view *view,
	float x,
	float y,
	int button)
{
	/* Moves the pointer to the place. */
	browser_view_pointer_move(view, x, y, 0);

	/* Presses the button, and lets it go. */
	browser_view_pointer_button(view, x, y, button, 1, 0);
	browser_view_pointer_button(view, x, y, button, 0, 0);
}

/* Presses one key and lets it go. */
static void
autopilot_key_press(
	struct browser_view *view,
	const char *key,
	const char *code,
	const char *text,
	uint32_t modifiers)
{
	/* Presses the key, and lets it go. */
	browser_view_key(view, key, code, text, 1, 0, modifiers);
	browser_view_key(view, key, code, text, 0, 0, modifiers);
}

/* Types printable ASCII characters one by one, each as its own key press. */
static void
autopilot_type(
	struct browser_view *view,
	const char *text)
{
	char key[2];
	char code[16];
	const char *cursor;

	/* Presses the key of each character. */
	for (cursor = text;
	     *cursor != '\0';
	     cursor++) {
		if (*cursor < 0x20 || *cursor > 0x7e)
			continue;
		key[0] = *cursor;
		key[1] = '\0';
		autopilot_code_of(*cursor, code, sizeof(code));
		autopilot_key_press(view, key, code, key, 0);
	}
}

/* Rounds microseconds up to the milliseconds a wait of the window's loop takes. */
static int
autopilot_milliseconds(
	uint64_t microseconds)
{
	uint64_t milliseconds;

	/* Up, so that the time has come when the wait ends; a very long wait is cut to what an int holds. */
	milliseconds = (microseconds + 999U) / 1000U;
	if (milliseconds > 1000000U)
		milliseconds = 1000000U;

	/* The wait. */
	return (int)milliseconds;
}

/* Writes the line that says the command line was no command. */
static void
autopilot_bad(
	struct shell_autopilot *autopilot)
{
	/* The number of the line in the file. */
	printf("ZBROWSER AUTOPILOT bad line=%u\n", autopilot->line_number);
	fflush(stdout);
}
